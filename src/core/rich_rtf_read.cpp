#include "rich_rtf_read.h"

namespace eve::rich::rtf {
namespace {
constexpr size_t kMaxGroups = 256;          // deeper groups are skipped
constexpr size_t kMaxStyleTokens = 128;     // formatting words kept per style
constexpr size_t kReplayBudget = 4'000'000; // style tokens replayed over the whole document
constexpr int kMaxIndent = 12'000;          // twips of \li \ri \fi
constexpr int kMaxSpace = 5'000;            // twips of \sb \sa
constexpr size_t kLeadLength = 24;          // characters of a paragraph kept to recognise a label written as text
constexpr size_t kMaxLabelWidth = 6;        // the longest "label" that a tab can follow

constexpr bool isLetter(uint8_t c) noexcept {
    const auto lower = static_cast<uint8_t>(c | 0x20);
    return lower >= 'a' && lower <= 'z';
}
constexpr bool isDigit(uint8_t c) noexcept { return c >= '0' && c <= '9'; }
constexpr bool isBlank(uint8_t c) noexcept { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
constexpr int hexValue(uint8_t c) noexcept {
    if (isDigit(c)) return c - '0';
    const auto lower = static_cast<uint8_t>(c | 0x20);
    return lower >= 'a' && lower <= 'f' ? lower - 'a' + 10 : -1;
}

// Adds `from` to a small buffer that holds at most `limit` characters.
void append(std::wstring& to, std::wstring_view from, size_t limit, bool raw = false) {
    for (const wchar_t c : from) {
        if (to.size() >= limit) return;
        if (raw || c >= 0x20) to.push_back(c);
    }
}

// A destination that holds tables of the header: a paragraph word there means the group lost its closing brace.
constexpr bool isHeader(Dest dest, bool paragraphMark) noexcept {
    switch (dest) {
    case Dest::fontTable: case Dest::font: case Dest::colorTable: case Dest::styleSheet: case Dest::info:
    case Dest::title: case Dest::listTable: case Dest::list: case Dest::listLevel: case Dest::levelText:
    case Dest::overrides: case Dest::override_:
        return true;
    case Dest::style:
        return paragraphMark;   // a style may hold \pard, so only a paragraph mark proves the group was left open
    default:
        return false;
    }
}

// Some converters turn the label of a list paragraph into plain text ("2.", a tab) and keep the list reference.
bool writtenLabel(std::wstring_view lead, std::wstring_view label) noexcept {
    const size_t from = lead.find_first_not_of(L" \u00A0");
    if (from == std::wstring_view::npos) return false;
    lead.remove_prefix(from);
    if (lead.starts_with(label)) return true;
    const size_t tab = lead.find(L'\t');
    return tab > 0 && tab <= kMaxLabelWidth && lead.substr(0, tab).find_first_of(L" \u00A0") == std::wstring_view::npos;
}
}

void cleanText(std::wstring& text) {
    size_t out = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        wchar_t c = text[i];
        if (c < 0x20 || (c >= 0x7F && c <= 0x9F) || c == 0xFFFE || c == 0xFFFF) continue;
        if (c >= 0xD800 && c <= 0xDBFF) {
            if (i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
                text[out++] = c;
                c = text[++i];
            } else {
                c = 0xFFFD;
            }
        } else if (c >= 0xDC00 && c <= 0xDFFF) {
            c = 0xFFFD;
        }
        text[out++] = c;
    }
    text.resize(out);
}

Reader::Reader(std::span<const uint8_t> input, Resources& resources, Builder& builder, bool counting)
    : data_(input.data()), size_(input.size()), res_(resources), out_(builder), counting_(counting),
      replayBudget_(kReplayBudget) {
    st_.reserve(64);
    st_.emplace_back();
}

void Reader::run() {
    while (pos_ < size_ && !out_.full()) {
        switch (data_[pos_]) {
        case '{': ++pos_; open(); break;
        case '}': ++pos_; close(); break;
        case '\\': ++pos_; control(); break;
        default: literals(); break;
        }
    }
    finish();
}

void Reader::open() {
    skip_ = 0;
    flush();
    if (st_.size() > kMaxGroups) return skipGroup();
    Group child = st_.back();
    child.owner = false;
    child.hook = Hook::none;
    child.ownsLink = false;
    if (child.dest == Dest::styleSheet) {
        child.dest = Dest::style;
        child.owner = true;
        style_ = {};
    } else if (child.dest == Dest::fontTable && !(pos_ + 1 < size_ && data_[pos_] == '\\' && data_[pos_ + 1] == '*')) {
        child.dest = Dest::font;   // one entry: {\f0\fswiss Arial;}; a starred group such as \*\falt is part of the entry
        child.owner = true;
        font_ = {};
    }
    st_.push_back(std::move(child));
}

void Reader::close() {
    skip_ = 0;
    if (st_.size() <= 1) return;   // a stray brace
    closeGroup();
    if (st_.size() == 1) {
        // Whatever follows the last brace is ignored, unless the document goes on after a misplaced one.
        while (pos_ < size_ && isBlank(data_[pos_])) ++pos_;
        if (pos_ < size_ && data_[pos_] != '{' && data_[pos_] != '\\') pos_ = size_;
    }
}

void Reader::closeGroup() {
    flush();
    Group& group = st_.back();
    if (group.owner) commit(group);
    switch (group.hook) {
    case Hook::field:
        if (!fields_.empty()) fields_.pop_back();
        break;
    case Hook::result:
        if (group.ownsLink) {
            out_.endLink();
            inLink_ = false;
        }
        break;
    case Hook::box:
        if (paraOpen_) synthesizeMarker(group);
        out_.endBox(group.pf);
        if (!saved_.empty()) {
            Saved& saved = saved_.back();
            rowDef_ = std::move(saved.rowDef);
            rowOpen_ = saved.rowOpen;
            paraOpen_ = saved.paraOpen;
            markerSeen_ = saved.markerSeen;
            saved_.pop_back();
        }
        break;
    case Hook::none:
        break;
    }
    st_.pop_back();
}

// Skips what is left of the group that was just opened, including its closing brace. A byte is looked at once.
void Reader::skipGroup() {
    size_t depth = 1;
    size_t at = pos_;
    while (at < size_) {
        const uint8_t c = data_[at++];
        if (c == '{') {
            ++depth;
        } else if (c == '}') {
            if (--depth == 0) break;
        } else if (c == '\\' && at < size_) {
            const uint8_t next = data_[at];
            if (next == '{' || next == '}' || next == '\\') {
                ++at;
            } else if (next == 'b' && at + 2 < size_ && data_[at + 1] == 'i' && data_[at + 2] == 'n' &&
                       (at + 3 >= size_ || !isLetter(data_[at + 3]))) {
                // \binN: N raw bytes follow, and braces among them are not structure
                at += 3;
                const bool negative = at < size_ && data_[at] == '-';
                if (negative) ++at;
                int64_t count = 0;
                for (; at < size_ && isDigit(data_[at]); ++at)
                    if (count < 3'000'000'000) count = count * 10 + (data_[at] - '0');
                if (at < size_ && data_[at] == ' ') ++at;
                if (!negative) at += static_cast<size_t>(std::min<int64_t>(count, static_cast<int64_t>(size_ - at)));
            }
        }
    }
    pos_ = at;
}

void Reader::skipHere() {
    if (st_.size() < 3) return;   // never the document itself
    skipGroup();
    closeGroup();
}

void Reader::finish() {
    flush();
    const Group last = st_.back();
    while (st_.size() > 1) closeGroup();
    if (paraOpen_) synthesizeMarker(last);
    out_.finish(last.pf);
}

bool Reader::takesText(const Group& group) noexcept {
    if (group.suppress) return false;
    switch (group.dest) {
    case Dest::body: return !group.cf.hidden;
    case Dest::fontTable: case Dest::font: case Dest::colorTable: case Dest::title: case Dest::marker:
    case Dest::fieldInst: case Dest::levelText: case Dest::bookmark: case Dest::shapeName:
        return true;
    default:
        return false;
    }
}

const Font* Reader::fontOf(const Group& group) {
    const int key = group.cf.rtl && group.cf.complexFont >= 0 ? group.cf.complexFont : group.cf.font;
    if (key != fontKey_ || fontCacheGen_ != fontsGen_) {
        fontCache_ = res_.font(key);
        fontKey_ = key;
        fontCacheGen_ = fontsGen_;
    }
    return fontCache_;
}

// The code page the bytes of this group are in: the font's, else the document's.
int Reader::pageOf(const Group& group) {
    if (group.dest == Dest::font || group.dest == Dest::fontTable) {
        const int page = charsetCodePage(font_.charset);
        return page > 0 && knownCodePage(page) ? page : docCodePage_;
    }
    const Font* font = fontOf(group);
    const int page = font ? font->codePage : 0;
    const bool utf8Document = docCodePage_ == CP_UTF8 && page == 1252;   // a font that only says "ANSI" does not undo UTF-8
    return page != 0 && !utf8Document ? page : docCodePage_;
}

void Reader::emit(int page, uint8_t byte) {
    if (byte < 0x20) {
        text_.push_back(static_cast<wchar_t>(byte));   // list templates use 0-8 for "the number of level n"
        return;
    }
    if (page == kSymbolPage) {
        const Font* font = fontOf(st_.back());
        if (const wchar_t glyph = symbolGlyph(font ? font->symbol : SymbolFont::other, byte)) text_.push_back(glyph);
        return;
    }
    if (byte < 0x80 && !decoder_.pending()) {
        text_.push_back(static_cast<wchar_t>(byte));
        return;
    }
    decoder_.feed(page, byte, text_);
}

void Reader::putChar(wchar_t c) {
    const Group& group = st_.back();
    if (!takesText(group)) return;
    if (c >= 0xF020 && c <= 0xF0FF) {
        // the private-use code points of a symbol font (Word writes bullets as \u-3913) become real characters
        const Font* font = fontOf(group);
        const bool mapped = font && (font->symbol == SymbolFont::symbol || font->symbol == SymbolFont::wingdings);
        c = mapped ? symbolGlyph(font->symbol, static_cast<uint8_t>(c & 0xFF)) : symbolPrivate(c);
    }
    text_.push_back(c);
}

// A character written as a control symbol (\~ \_ \\ \{ \}): it counts as a fallback character of a \u.
void Reader::symbolChar(wchar_t c) {
    if (skip_) {
        --skip_;
        return;
    }
    putChar(c);
}

void Reader::unicode(Group& group, bool has, int value) {
    if (!has) return;
    int code = value < 0 ? value + 65536 : value;
    putChar(static_cast<wchar_t>(code & 0xFFFF));
    skip_ = group.uc;
}

void Reader::binary(int count) {
    if (count <= 0) return;
    const size_t bytes = std::min(static_cast<size_t>(count), size_ - pos_);
    if (st_.back().dest == Dest::picture && !counting_ && !picture_.tooBig) {
        if (picture_.data.size() + bytes > kMaxImageBytes)
            picture_.tooBig = true;
        else
            picture_.data.insert(picture_.data.end(), data_ + pos_, data_ + pos_ + bytes);
    }
    pos_ += bytes;
}

void Reader::flush() {
    if (text_.empty()) return;
    const Group& group = st_.back();
    switch (group.dest) {
    case Dest::body:
        cleanText(text_);
        if (!text_.empty() && begin(group.pf)) {
            if (lead_.size() < kLeadLength) lead_.append(text_, 0, kLeadLength - lead_.size());
            out_.text(text_, group.cf);
        }
        break;
    case Dest::fontTable:
    case Dest::font: fontText(); break;
    case Dest::colorTable: colorText(); break;
    case Dest::title: append(titleText_, text_, 256); break;
    case Dest::marker: append(markerText_, text_, 64); break;
    case Dest::fieldInst: append(instruction_, text_, 4096); break;
    case Dest::levelText: append(levelText_, text_, 64, true); break;
    case Dest::bookmark:
    case Dest::shapeName: append(nameText_, text_, 256); break;
    default: break;
    }
    text_.clear();
    decoder_.drop();
}

void Reader::control() {
    if (pos_ >= size_) return;
    const uint8_t c = data_[pos_];
    if (isLetter(c)) return word(false);
    ++pos_;
    switch (c) {
    case '\\': case '{': case '}': symbolChar(static_cast<wchar_t>(c)); break;
    case '\'': hexByte(); break;
    case '~': symbolChar(0x00A0); break;
    case '_': symbolChar(0x2011); break;
    case '*': star(); break;
    case '\r':
    case '\n':
        skip_ = 0;
        flush();
        paragraph();
        break;
    default: break;   // \- \| \: and the rest: nothing to show
    }
}

// "\*" marks a destination that a reader may not know: the control word after it says which.
void Reader::star() {
    skip_ = 0;
    if (pos_ + 1 < size_ && data_[pos_] == '\\' && isLetter(data_[pos_ + 1])) {
        ++pos_;
        word(true);
    }
}

void Reader::word(bool starred) {
    const size_t start = pos_;
    while (pos_ < size_ && isLetter(data_[pos_])) ++pos_;
    const std::string_view name(reinterpret_cast<const char*>(data_ + start), pos_ - start);
    bool has = false;
    int param = 0;
    if (pos_ < size_) {
        const bool negative = data_[pos_] == '-';
        size_t at = pos_ + (negative ? 1 : 0);
        if (at < size_ && isDigit(data_[at])) {
            int64_t value = 0;
            for (; at < size_ && isDigit(data_[at]); ++at)
                if (value < 3'000'000'000) value = value * 10 + (data_[at] - '0');
            param = static_cast<int>(std::min<int64_t>(value, 2'000'000'000));
            if (negative) param = -param;
            has = true;
            pos_ = at;
        }
    }
    if (pos_ < size_ && data_[pos_] == ' ') ++pos_;   // the delimiter belongs to the word
    skip_ = 0;
    const Word* found = name.size() <= 32 ? findWord(name) : nullptr;
    if (!found) {
        if (starred) skipHere();   // an ignorable destination that is not known
        return;
    }
    if (!(found->flags & kInline)) flush();
    const int value = (found->flags & kArg) ? found->arg : has ? param : (found->flags & kToggle) ? 1 : 0;
    dispatch(*found, value, has);
}

void Reader::hexByte() {
    const int high = pos_ < size_ ? hexValue(data_[pos_]) : -1;
    const int low = pos_ + 1 < size_ ? hexValue(data_[pos_ + 1]) : -1;
    if (high < 0 || low < 0) return;
    pos_ += 2;
    if (skip_) {
        --skip_;
        return;
    }
    const Group& group = st_.back();
    if (takesText(group)) emit(pageOf(group), static_cast<uint8_t>(high * 16 + low));
}

// A run of bytes that are not structure: text in the code page of the current font.
void Reader::literals() {
    if (st_.back().dest == Dest::picture) return pictureData();
    const Group& group = st_.back();
    const bool muted = !takesText(group);
    const int page = muted ? 0 : pageOf(group);
    while (pos_ < size_) {
        const uint8_t c = data_[pos_];
        if (c == '\\' || c == '{' || c == '}') return;
        ++pos_;
        if (c < 0x20) {
            if (c == '\t') {
                flush();
                tab();
            }
            continue;
        }
        if (skip_) {
            --skip_;
            continue;
        }
        if (!muted) emit(page, c);
    }
}

void Reader::dispatch(const Word& word, int value, bool has) {
    Group& group = st_.back();
    if (word.flags & kFormat) return formatWord(group, word.op, value);
    switch (word.op) {
    case Op::Nothing:
    case Op::NestRow:
        return;
    case Op::Skip: return skipHere();
    case Op::Par:
    case Op::NestCell: return paragraph();
    case Op::Line:
        if (group.dest == Dest::body && !group.suppress && !group.cf.hidden && begin(group.pf)) out_.lineBreak();
        return;
    case Op::Tab: return tab();
    case Op::Page: return pageBreak(false);
    case Op::Sect: return pageBreak(true);
    case Op::SbkNone: out_.continuousSection(); return;
    case Op::Cell: return cell();
    case Op::Row: return row();
    case Op::Char: putChar(static_cast<wchar_t>(word.arg)); return;
    case Op::FootnoteMark:
        for (const wchar_t c : std::to_wstring(++footnotes_)) putChar(c);
        return;
    case Op::Uc: group.uc = static_cast<uint8_t>(std::clamp(value, 0, 10)); return;
    case Op::U: return unicode(group, has, value);
    case Op::Bin: return binary(value);
    case Op::CodePage:
        if (!(word.arg == 1252 && codePageNamed_)) docCodePage_ = knownCodePage(word.arg) ? word.arg : 1252;
        return;
    case Op::AnsiCpg:
        docCodePage_ = knownCodePage(value) ? value : 1252;
        codePageNamed_ = true;
        return;
    case Op::Deff:
        res_.defaultFont = value;
        ++fontsGen_;
        return;
    default: return destination(group, word, value);
    }
}

void Reader::formatWord(Group& group, Op op, int value) {
    if (op == Op::Pard && group.dest != Dest::style) {
        recover(false);
        return applyFormat(st_.back(), op, value);   // the group may be another one now
    }
    switch (group.dest) {
    case Dest::fontTable:
    case Dest::font:
        if (op == Op::Font) beginFont(value);
        return;
    case Dest::override_:
        if (op == Op::ListRef) overrideLs_ = value;
        return;
    case Dest::style:
        if (group.owner && style_.def.tokens.size() < kMaxStyleTokens) style_.def.tokens.emplace_back(op, value);
        break;
    default:
        break;
    }
    applyFormat(group, op, value);
}

void Reader::applyFormat(Group& group, Op op, int value) {
    CharFormat& cf = group.cf;
    ParaFormat& pf = group.pf;
    switch (op) {
    case Op::Plain: cf = CharFormat{}; break;
    case Op::Bold: cf.bold = value != 0; break;
    case Op::Italic: cf.italic = value != 0; break;
    case Op::Underline: cf.underline = value != 0; break;
    case Op::Strike: cf.strike = value != 0; break;
    case Op::Hidden: cf.hidden = value != 0; break;
    case Op::Caps: cf.caps = value != 0; break;
    case Op::SmallCaps: cf.smallCaps = value != 0; break;
    case Op::Script: cf.script = static_cast<int8_t>(value); break;
    case Op::Raise: cf.script = value > 0 ? 1 : 0; break;
    case Op::Lower: cf.script = value > 0 ? -1 : 0; break;
    case Op::Font: cf.font = value >= 0 ? value : -1; break;
    case Op::FontSize:
        if (value > 0) cf.size = std::min(value, 1000);
        break;
    case Op::Color: cf.color = res_.color(value); break;
    case Op::Highlight: cf.back = res_.color(value); break;
    case Op::Spread: cf.spacing = std::clamp(value, -4000, 10000) * 5; break;
    case Op::SpreadTw: cf.spacing = std::clamp(value, -20000, 20000); break;
    case Op::ComplexFont: cf.complexFont = value >= 0 ? value : -1; break;
    case Op::ComplexSize:
        if (value > 0) cf.complexSize = std::min(value, 1000);
        break;
    case Op::Rtl: cf.rtl = value != 0; break;
    case Op::Pard:
        pf = ParaFormat{};
        group.target = Target::none;
        group.sides = 0;
        break;
    case Op::Align: pf.align = static_cast<uint8_t>(std::clamp(value, 0, 3)); break;
    case Op::Left: pf.left = std::clamp(value, -kMaxIndent, kMaxIndent); break;
    case Op::Right: pf.right = std::clamp(value, -kMaxIndent, kMaxIndent); break;
    case Op::First: pf.first = std::clamp(value, -kMaxIndent, kMaxIndent); break;
    case Op::Before: pf.before = std::clamp(value, 0, kMaxSpace); break;
    case Op::After: pf.after = std::clamp(value, 0, kMaxSpace); break;
    case Op::LineSpace: pf.lineValue = std::clamp(value, -20000, 20000); break;
    case Op::LineMult: pf.lineMultiple = value; break;
    case Op::PageBefore: pf.pageBreakBefore = value != 0; break;
    case Op::RtlPar: pf.rtl = value != 0; break;
    case Op::ListRef: pf.list = value >= 0 ? value : -1; break;
    case Op::Level: pf.level = std::clamp(value, 0, 8); break;
    case Op::BorderSide:
        group.target = Target::paragraph;
        group.sides = static_cast<uint8_t>(value);
        break;
    case Op::BorderStyle:
    case Op::BorderWidth:
    case Op::BorderColor: border(group, op, value); break;
    case Op::ShadeBack: pf.shade.back = res_.color(value); break;
    case Op::ShadeFore: pf.shade.fore = res_.color(value); break;
    case Op::ShadePercent: pf.shade.percent = std::clamp(value, 0, 10000); break;
    default: break;
    }
}

// \brdrs, \brdrw and \brdrcf describe the border sides that \brdrt, \clbrdrt or \trbrdrt selected before them.
void Reader::border(Group& group, Op op, int value) {
    if (group.target == Target::none || !group.sides) return;
    if (group.target != Target::paragraph && rowOpen_) return;   // the row is already being built
    for (size_t side = 0; side < 6; ++side) {
        if (!(group.sides & (1u << side))) continue;
        Border* target = nullptr;
        switch (group.target) {
        case Target::paragraph:
            if (side < 4) target = &group.pf.border[side];
            break;
        case Target::cell:
            if (side < 4) target = &rowDef_.next.border[side];
            break;
        case Target::row:
            target = &rowDef_.border[side];
            break;
        case Target::none:
            break;
        }
        if (!target) continue;
        if (op == Op::BorderStyle) {
            if (value) target->on = true; else *target = Border{};
        } else if (op == Op::BorderWidth) {
            target->width = std::clamp(value, 0, 255);
        } else {
            target->color = res_.color(value);
        }
    }
}

void Reader::replay(const std::unordered_map<int, StyleDef>& styles, int number, Group& group) {
    // the style and the styles it is based on, the oldest applied first
    std::array<const StyleDef*, 16> chain{};
    size_t length = 0;
    for (int at = number; length < chain.size();) {
        const auto found = styles.find(at);
        if (found == styles.end()) break;
        chain[length++] = &found->second;
        at = found->second.basedOn;
        if (at < 0) break;
    }
    for (size_t i = length; i-- > 0;)
        for (const auto& [op, value] : chain[i]->tokens) {
            if (replayBudget_ == 0) return;
            --replayBudget_;
            applyFormat(group, op, value);
        }
}

// A header group that lost its closing brace would swallow the body: the first paragraph word ends it.
void Reader::recover(bool paragraphMark) {
    while (st_.size() > 2 && isHeader(st_.back().dest, paragraphMark)) closeGroup();
}

bool Reader::begin(const ParaFormat& format) {
    if (out_.full()) return false;
    ensureRow(format);
    if (!paraOpen_) {
        paraOpen_ = true;
        if (format.pageBreakBefore) out_.pageBreak(format, false);
    }
    return true;
}

void Reader::ensureRow(const ParaFormat& format) {
    if (rowOpen_ || rowDef_.cells.empty()) return;
    rowOpen_ = true;
    out_.beginRow(rowDef_, format);
}

void Reader::resetParagraph() {
    paraOpen_ = false;
    markerSeen_ = false;
    lead_.clear();
    decoder_.drop();
}

// A list paragraph without the label Word computed gets one from the list table, unless the text has it already.
void Reader::synthesizeMarker(const Group& group) {
    if (markerSeen_ || group.pf.list < 0) return;
    markerSeen_ = true;
    std::wstring label = listLabel(group.pf);
    if (label.empty() || writtenLabel(lead_, label)) return;
    out_.marker(std::move(label), group.cf);
}

void Reader::tab() {
    const Group& group = st_.back();
    if (group.dest != Dest::body || group.suppress || group.cf.hidden) return;
    if (!begin(group.pf)) return;
    if (lead_.size() < kLeadLength) lead_.push_back(L'\t');
    out_.tab();
}

void Reader::paragraph() {
    recover(true);
    const Group& group = st_.back();
    if (group.dest != Dest::body || group.suppress) return;
    if (group.cf.hidden && !paraOpen_) return resetParagraph();   // a hidden paragraph leaves no line
    if (!begin(group.pf)) return;
    synthesizeMarker(group);
    out_.endParagraph(group.pf);
    resetParagraph();
}

void Reader::cell() {
    recover(true);
    const Group& group = st_.back();
    if (group.dest != Dest::body) return;
    ensureRow(group.pf);
    if (paraOpen_) synthesizeMarker(group);
    if (rowOpen_) out_.endCell(group.pf); else out_.endParagraph(group.pf);
    resetParagraph();
}

void Reader::row() {
    recover(true);
    const Group& group = st_.back();
    if (group.dest != Dest::body) return;
    if (rowOpen_) out_.endRow(group.pf);
    rowOpen_ = false;
    rowDef_ = RowDef{};
    resetParagraph();
}

void Reader::pageBreak(bool section) {
    recover(true);
    const Group& group = st_.back();
    if (group.dest != Dest::body) return;
    if (paraOpen_) synthesizeMarker(group);
    out_.pageBreak(group.pf, section);
    paraOpen_ = false;   // the text after the break starts a paragraph of its own, but keeps the label it had
}
}
