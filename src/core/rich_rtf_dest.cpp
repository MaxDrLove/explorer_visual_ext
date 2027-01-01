#include "rich_rtf_read.h"
#include <cstring>

namespace eve::rich::rtf {
namespace {
constexpr size_t kMaxFonts = 1000;
constexpr size_t kMaxColors = 1000;
constexpr size_t kMaxStyles = 4096;
constexpr size_t kMaxLists = 4096;
constexpr size_t kMaxCounters = 20'000;
constexpr size_t kMaxAnchors = 2000;
constexpr size_t kMaxFields = 16;
constexpr size_t kMaxCells = 64;            // per table row
constexpr size_t kMaxHref = 2048;
constexpr size_t kTotalImageBytes = 8 * MiB;
constexpr int kMaxEdge = 1'000'000;         // twips
constexpr int kMaxStart = 1'000'000;        // \levelstartat

constexpr wchar_t lowerAscii(wchar_t c) noexcept { return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c + 32) : c; }
constexpr bool isLetter(wchar_t c) noexcept { return lowerAscii(c) >= L'a' && lowerAscii(c) <= L'z'; }
constexpr bool isBlank(wchar_t c) noexcept { return c == L' ' || c == L'\t' || c == 0x00A0; }
constexpr bool isControl(wchar_t c) noexcept { return c < 0x20 || (c >= 0x7F && c <= 0x9F); }

// Text without control characters, trimmed, runs of blanks collapsed, at most `limit` characters.
std::wstring tidy(std::wstring_view text, size_t limit) {
    std::wstring out;
    bool gap = false;
    for (const wchar_t c : text) {
        if (isControl(c)) continue;
        if (isBlank(c)) {
            gap = !out.empty();
            continue;
        }
        if (out.size() + (gap ? 1 : 0) >= limit) break;
        if (gap) out.push_back(L' ');
        gap = false;
        out.push_back(c);
    }
    return out;
}

bool endsWith(std::wstring_view text, std::wstring_view suffix) noexcept {
    return text.size() >= suffix.size() &&
           std::ranges::equal(text.substr(text.size() - suffix.size()), suffix, {}, lowerAscii);
}

// The name of a font for CSS: no quotes or markup, and without the script that Windows adds to the name of a font
// ("Arial CE") that an installed font family answers to under its plain name.
std::wstring fontName(std::wstring_view raw) {
    std::wstring name;
    for (const wchar_t c : raw)
        if (!isControl(c) && std::wstring_view(L"\"'\\;{}<>&").find(c) == std::wstring_view::npos) name.push_back(c);
    name = tidy(name, 64);
    static constexpr std::wstring_view kScripts[] = {L" ce", L" cyr", L" greek", L" tur", L" baltic", L" (hebrew)",
                                                     L" (arabic)", L" (vietnamese)", L" (thai)"};
    for (const std::wstring_view script : kScripts)
        if (name.size() > script.size() && endsWith(name, script)) {
            name.resize(name.size() - script.size());
            break;
        }
    return name;
}

const wchar_t* genericFamily(int family, std::wstring_view name) {
    switch (family) {
    case 1: case 7: return L"serif";
    case 2: case 6: return L"sans-serif";
    case 3: return L"monospace";
    case 4: return L"cursive";
    case 5: return L"fantasy";
    default: break;
    }
    std::wstring lower(name);
    for (auto& c : lower) c = lowerAscii(c);
    const auto has = [&](std::initializer_list<std::wstring_view> words) {
        return std::ranges::any_of(words, [&](std::wstring_view word) { return lower.find(word) != std::wstring::npos; });
    };
    if (has({L"courier", L"consolas", L"mono", L"lucida console", L"terminal", L"fixedsys"})) return L"monospace";
    if (has({L"times", L"georgia", L"cambria", L"garamond", L"palatino", L"book antiqua", L"century", L"constantia"}))
        return L"serif";
    return L"sans-serif";
}

// The target of a HYPERLINK field, from its instruction: a URL, a bookmark ("#name"), or both ("url#name"). Nothing for
// any other field, and for a target that is not a bookmark or an http, https, mailto, ftp or file address.
std::wstring hyperlinkTarget(std::wstring_view field) {
    size_t i = 0;
    const auto blanks = [&] {
        while (i < field.size() && isBlank(field[i])) ++i;
    };
    const auto argument = [&] {   // a quoted or a bare word; a backslash in quotes escapes the next character
        blanks();
        std::wstring out;
        if (i < field.size() && field[i] == L'"') {
            for (++i; i < field.size() && field[i] != L'"'; ++i) {
                if (field[i] == L'\\' && i + 1 < field.size()) ++i;
                out.push_back(field[i]);
            }
            if (i < field.size()) ++i;
        } else {
            while (i < field.size() && !isBlank(field[i])) out.push_back(field[i++]);
        }
        return out;
    };
    blanks();
    constexpr std::wstring_view kType = L"hyperlink";
    if (field.size() - i < kType.size() || !std::ranges::equal(field.substr(i, kType.size()), kType, {}, lowerAscii))
        return {};
    i += kType.size();
    if (i < field.size() && isLetter(field[i])) return {};
    std::wstring target, fragment;
    for (;;) {
        blanks();
        if (i >= field.size()) break;
        if (field[i] == L'\\' && i + 1 < field.size() && isLetter(field[i + 1])) {
            const wchar_t name = lowerAscii(field[i + 1]);
            i += 2;
            if (name == L'l') fragment = argument();
            else if (name == L'o' || name == L't') (void)argument();   // the screen tip and the frame: not shown
            continue;   // \m \n \h: no argument
        }
        std::wstring word = argument();
        if (target.empty()) target = std::move(word);
    }
    if (!fragment.empty()) target += L'#' + fragment;
    std::erase_if(target, isControl);
    while (!target.empty() && isBlank(target.back())) target.pop_back();
    const size_t first = target.find_first_not_of(L" \t\u00A0");
    if (first == std::wstring::npos || target.size() - first > kMaxHref) return {};
    target.erase(0, first);
    if (target.front() == L'#') return target.size() > 1 ? target : std::wstring{};
    const size_t colon = target.find(L':');
    if (colon == std::wstring::npos || colon > 8) return {};
    std::wstring scheme = target.substr(0, colon);
    for (auto& c : scheme) c = lowerAscii(c);
    static constexpr std::wstring_view kSchemes[] = {L"http", L"https", L"mailto", L"ftp", L"file"};
    return std::ranges::find(kSchemes, scheme) != std::end(kSchemes) ? target : std::wstring{};
}

constexpr auto kHexDigit = [] {
    std::array<int8_t, 256> table{};
    table.fill(-1);
    for (int i = 0; i < 10; ++i) table[static_cast<size_t>('0' + i)] = static_cast<int8_t>(i);
    for (int i = 0; i < 6; ++i) table[static_cast<size_t>('a' + i)] = table[static_cast<size_t>('A' + i)] = static_cast<int8_t>(10 + i);
    return table;
}();

// The pixels of a \wbitmap (a device bitmap: top-down rows of 24- or 32-bit pixels, rows padded to `rowBytes`) as a DIB.
std::vector<uint8_t> deviceDib(std::span<const uint8_t> pixels, uint32_t width, uint32_t height, uint32_t bits, size_t rowBytes) {
    const size_t stride = size_t{width} * (bits / 8);
    const size_t padded = (stride + 3) & ~size_t{3};
    std::vector<uint8_t> dib(40 + padded * height);
    const auto put32 = [&](size_t at, uint32_t value) {
        for (size_t k = 0; k < 4; ++k) dib[at + k] = static_cast<uint8_t>(value >> (8 * k));
    };
    put32(0, 40);
    put32(4, width);
    put32(8, static_cast<uint32_t>(-static_cast<int32_t>(height)));   // negative: the rows run top-down
    dib[12] = 1;
    dib[14] = static_cast<uint8_t>(bits);
    for (size_t row = 0; row < height; ++row) std::memcpy(&dib[40 + row * padded], &pixels[row * rowBytes], stride);
    return dib;
}

int cssPixels(int64_t value) noexcept { return static_cast<int>(std::clamp<int64_t>(value, 1, 8192)); }
}

void Reader::destination(Group& group, const Word& word, int value) {
    const bool body = group.dest == Dest::body;
    const bool deep = st_.size() >= 3;   // the group of \rtf itself is never a destination
    switch (word.op) {
    case Op::FontTbl:
        if (body && deep) {
            group.dest = Dest::fontTable;
            group.owner = true;
            font_ = {};
        }
        return;
    case Op::ColorTbl:
        if (body && deep) {
            group.dest = Dest::colorTable;
            group.owner = true;
            color_ = {};
        }
        return;
    case Op::StyleSheet:
        if (body && deep) group.dest = Dest::styleSheet;
        return;
    case Op::Info:
        if (body && deep) group.dest = Dest::info;
        return;
    case Op::Title:
        if (group.dest != Dest::info) return skipHere();
        group.dest = Dest::title;
        group.owner = true;
        titleText_.clear();
        return;
    case Op::ListTable:
        if (body && deep) group.dest = Dest::listTable;
        return;
    case Op::List:
        if (group.dest != Dest::listTable) return;
        group.dest = Dest::list;
        group.owner = true;
        listDef_ = {};
        listId_ = -1;
        levelIndex_ = -1;
        return;
    case Op::ListLevel:
        if (group.dest != Dest::list) return;
        group.dest = Dest::listLevel;
        ++levelIndex_;
        return;
    case Op::LevelText:
        if (group.dest != Dest::listLevel) return;
        group.dest = Dest::levelText;
        group.owner = true;
        levelText_.clear();
        return;
    case Op::ListOverrides:
        if (body && deep) group.dest = Dest::overrides;
        return;
    case Op::ListOverride:
        if (group.dest != Dest::overrides) return;
        group.dest = Dest::override_;
        group.owner = true;
        overrideList_ = overrideLs_ = -1;
        return;
    case Op::ListId:
        if (group.dest == Dest::list) listId_ = value;
        else if (group.dest == Dest::override_) overrideList_ = value;
        return;
    case Op::LevelNfc:
        if (group.dest == Dest::listLevel && levelIndex_ >= 0 && levelIndex_ < 9)
            listDef_.levels[static_cast<size_t>(levelIndex_)].nfc = value;
        return;
    case Op::LevelStart:
        if (group.dest == Dest::listLevel && levelIndex_ >= 0 && levelIndex_ < 9)
            listDef_.levels[static_cast<size_t>(levelIndex_)].start = std::clamp(value, 0, kMaxStart);
        return;
    case Op::ListText:
        if (body && deep && takesText(group)) {
            group.dest = Dest::marker;
            group.owner = true;
            markerText_.clear();
        }
        return;
    case Op::Field:
        if (!body || !takesText(group) || group.hook != Hook::none || fields_.size() >= kMaxFields) return skipHere();
        group.hook = Hook::field;
        fields_.emplace_back();
        return;
    case Op::FldInst:
        if (!body || fields_.empty()) return skipHere();
        group.dest = Dest::fieldInst;
        group.owner = true;
        instruction_.clear();
        return;
    case Op::FldRslt:
        if (fields_.empty() || group.hook != Hook::none) return;
        group.hook = Hook::result;
        return openResult(group);
    case Op::Pict:
        if (!body || !takesText(group)) return skipHere();
        group.dest = Dest::picture;
        group.owner = true;
        picture_ = {};
        return;
    case Op::ShpTxt:
        // the box is reported to the builder only once it is sure to be closed again, so the tests come first
        if (!body || !takesText(group) || group.hook != Hook::none || !deep || !out_.beginBox()) return skipHere();
        group.hook = Hook::box;
        group.cf = CharFormat{};
        group.pf = ParaFormat{};
        saved_.push_back(Saved{std::move(rowDef_), rowOpen_, paraOpen_, markerSeen_});
        rowDef_ = RowDef{};
        rowOpen_ = paraOpen_ = markerSeen_ = false;
        return;
    case Op::Sp:
        shapeName_.clear();
        return;
    case Op::Sn:
        if (body && deep) {
            group.dest = Dest::shapeName;
            group.owner = true;
            nameText_.clear();
        }
        return;
    case Op::Sv:
        if (shapeName_ != L"pib") return skipHere();   // only the picture of a shape is of interest
        return;
    case Op::Bkmk:
        if (!body || !takesText(group)) return skipHere();
        group.dest = Dest::bookmark;
        group.owner = true;
        nameText_.clear();
        return;
    case Op::Upr: group.suppress = true; return;
    case Op::Ud: group.suppress = false; return;

    case Op::FontFamily:
        if (font_.active && (group.dest == Dest::font || group.dest == Dest::fontTable)) font_.family = value;
        return;
    case Op::FontCharset:
        if (font_.active && (group.dest == Dest::font || group.dest == Dest::fontTable)) font_.charset = value;
        return;
    case Op::Red:
    case Op::Green:
    case Op::Blue:
        if (group.dest != Dest::colorTable) return;
        (word.op == Op::Red ? color_.red : word.op == Op::Green ? color_.green : color_.blue) = std::clamp(value, 0, 255);
        color_.seen = true;
        return;
    case Op::BasedOn:
        if (group.dest == Dest::style && group.owner) style_.def.basedOn = value >= 0 ? value : -1;
        return;
    case Op::ParaStyle:
    case Op::CharStyle: {
        const bool paragraph = word.op == Op::ParaStyle;
        if (group.dest == Dest::style) {
            if (group.owner) {
                style_.kind = paragraph ? 0 : 1;
                style_.number = value;
            }
        } else if (body) {
            replay(paragraph ? paraStyles_ : charStyles_, value, group);
        }
        return;
    }
    case Op::OtherStyle:
        if (group.dest == Dest::style && group.owner) style_.kind = 2;
        return;

    case Op::PictKind: if (group.dest == Dest::picture) picture_.kind = value; return;
    case Op::PictW: if (group.dest == Dest::picture) picture_.width = value; return;
    case Op::PictH: if (group.dest == Dest::picture) picture_.height = value; return;
    case Op::PictGoalW: if (group.dest == Dest::picture) picture_.goalWidth = value; return;
    case Op::PictGoalH: if (group.dest == Dest::picture) picture_.goalHeight = value; return;
    case Op::PictScaleX: if (group.dest == Dest::picture) picture_.scaleX = value > 0 ? std::min(value, 10'000) : 100; return;
    case Op::PictScaleY: if (group.dest == Dest::picture) picture_.scaleY = value > 0 ? std::min(value, 10'000) : 100; return;
    case Op::PictBits: if (group.dest == Dest::picture) picture_.bits = value; return;
    case Op::PictPlanes: if (group.dest == Dest::picture) picture_.planes = value; return;
    case Op::PictRow: if (group.dest == Dest::picture) picture_.rowBytes = value; return;

    case Op::RowDefine: case Op::RowGap: case Op::RowLeft: case Op::RowHeader: case Op::CellEdge:
    case Op::CellMerge: case Op::CellVMerge: case Op::CellAlign: case Op::CellBorderSide: case Op::RowBorderSide:
    case Op::CellShadeBack: case Op::CellShadeFore: case Op::CellShadePercent:
        return tableWord(group, word, value);
    default:
        return;
    }
}

void Reader::tableWord(Group& group, const Word& word, int value) {
    if (group.dest != Dest::body) return;
    if (word.op == Op::RowDefine) {
        if (!rowOpen_) rowDef_ = RowDef{};
        group.target = Target::none;
        return;
    }
    if (rowOpen_) return;   // Word repeats the definition of the row before \row; the first one stands
    switch (word.op) {
    case Op::CellEdge:
        if (rowDef_.cells.size() < kMaxCells) {
            rowDef_.next.right = std::clamp(value, -kMaxEdge, kMaxEdge);
            rowDef_.cells.push_back(rowDef_.next);
        }
        rowDef_.next = CellDef{};
        group.target = Target::none;
        return;
    case Op::RowGap: rowDef_.gap = std::clamp(value, 0, kMaxEdge); return;
    case Op::RowLeft: rowDef_.left = std::clamp(value, -kMaxEdge, kMaxEdge); return;
    case Op::RowHeader: rowDef_.header = true; return;
    case Op::CellMerge: rowDef_.next.hmerge = static_cast<uint8_t>(word.arg); return;
    case Op::CellVMerge: rowDef_.next.vmerge = static_cast<uint8_t>(word.arg); return;
    case Op::CellAlign: rowDef_.next.valign = static_cast<uint8_t>(word.arg); return;
    case Op::CellBorderSide:
        group.target = Target::cell;
        group.sides = static_cast<uint8_t>(word.arg);
        return;
    case Op::RowBorderSide:
        group.target = Target::row;
        group.sides = static_cast<uint8_t>(word.arg);
        return;
    case Op::CellShadeBack: rowDef_.next.shade.back = res_.color(value); return;
    case Op::CellShadeFore: rowDef_.next.shade.fore = res_.color(value); return;
    case Op::CellShadePercent: rowDef_.next.shade.percent = std::clamp(value, 0, 10'000); return;
    default: return;
    }
}

// What a destination made of its group: called when the group ends, with its text complete.
void Reader::commit(Group& group) {
    switch (group.dest) {
    case Dest::fontTable:
    case Dest::font: return commitFont();
    case Dest::colorTable:
        if (color_.seen) commitColor();
        return;
    case Dest::style: return commitStyle();
    case Dest::title:
        if (title_.empty()) title_ = tidy(titleText_, 256);
        titleText_.clear();
        return;
    case Dest::list: return commitList();
    case Dest::levelText: return commitLevelText();
    case Dest::override_: return commitOverride();
    case Dest::marker: return commitMarker(group);
    case Dest::bookmark: return commitBookmark();
    case Dest::shapeName:
        shapeName_ = tidy(nameText_, 64);
        nameText_.clear();
        return;
    case Dest::fieldInst: return commitInstruction();
    case Dest::picture: return commitPicture(group);
    default: return;
    }
}

void Reader::beginFont(int number) {
    commitFont();
    font_ = {};
    font_.active = true;
    font_.number = number;
}

// The text of the font table: the name of the entry being read, up to the ";" that ends it.
void Reader::fontText() {
    for (const wchar_t c : text_) {
        if (c == L';') commitFont();
        else if (font_.active && font_.name.size() < 128) font_.name.push_back(c);
    }
}

void Reader::commitFont() {
    if (!font_.active) return;
    FontBuild build = std::move(font_);
    font_ = {};
    if (build.number < 0 || (res_.fonts.size() >= kMaxFonts && !res_.fonts.contains(build.number))) return;
    Font font;
    font.name = fontName(build.name);
    font.charset = build.charset;
    font.symbol = symbolFontOf(font.name, build.charset);
    const int page = font.symbol != SymbolFont::none ? kSymbolPage : charsetCodePage(build.charset);
    font.codePage = page == kSymbolPage || (page > 0 && knownCodePage(page)) ? page : 0;
    font.generic = genericFamily(build.family, font.name);
    res_.fonts[build.number] = std::move(font);
    ++fontsGen_;
}

void Reader::colorText() {
    for (const wchar_t c : text_)
        if (c == L';') commitColor();
}

void Reader::commitColor() {
    if (res_.colors.size() < kMaxColors)
        res_.colors.push_back(color_.seen ? kColor | static_cast<uint32_t>(color_.red << 16 | color_.green << 8 | color_.blue) : 0);
    color_ = {};
}

void Reader::commitStyle() {
    StyleBuild build = std::move(style_);
    style_ = {};
    auto* table = build.kind == 0 ? &paraStyles_ : build.kind == 1 ? &charStyles_ : nullptr;
    if (!table || (table->size() >= kMaxStyles && !table->contains(build.number))) return;
    (*table)[build.number] = std::move(build.def);
}

// The label Word wrote in front of a list paragraph, in its own font.
void Reader::commitMarker(const Group& group) {
    markerSeen_ = true;
    std::wstring label = tidy(markerText_, 64);
    markerText_.clear();
    if (label.empty()) return;
    if (begin(st_[st_.size() - 2].pf)) out_.marker(std::move(label), group.cf);
}

// A list level's template: a length byte, the characters, and 0-8 for "the number of that level", then ";".
void Reader::commitLevelText() {
    std::wstring text = std::move(levelText_);
    levelText_.clear();
    if (!text.empty() && text.back() == L';') text.pop_back();
    if (!text.empty() && text.front() < 0x20) text.erase(text.begin());
    if (levelIndex_ >= 0 && levelIndex_ < 9) listDef_.levels[static_cast<size_t>(levelIndex_)].text = std::move(text);
}

void Reader::commitList() {
    if (listId_ < 0 || (lists_.size() >= kMaxLists && !lists_.contains(listId_))) return;
    lists_[listId_] = listDef_;
}

void Reader::commitOverride() {
    if (overrideList_ < 0 || overrideLs_ < 0 || (overrides_.size() >= kMaxLists && !overrides_.contains(overrideLs_))) return;
    overrides_[overrideLs_] = overrideList_;
}

void Reader::commitBookmark() {
    const std::wstring name = tidy(nameText_, 128);
    nameText_.clear();
    if (name.empty() || name == L"_GoBack" || anchors_ >= kMaxAnchors) return;
    ++anchors_;
    if (begin(st_.back().pf)) out_.anchor(name);
}

void Reader::commitInstruction() {
    if (!fields_.empty()) fields_.back().href = hyperlinkTarget(instruction_);
    instruction_.clear();
}

// The link of a hyperlink field covers the text of its result.
void Reader::openResult(Group& group) {
    if (inLink_ || fields_.back().href.empty()) return;
    out_.beginLink(fields_.back().href);
    group.ownsLink = true;
    inLink_ = true;
}

// Picture data is hex digits: the decoded bytes are kept only by the pass that builds the tree.
void Reader::pictureData() {
    if (counting_ || picture_.tooBig) {
        while (pos_ < size_ && data_[pos_] != '\\' && data_[pos_] != '{' && data_[pos_] != '}') ++pos_;
        return;
    }
    while (pos_ < size_) {
        const uint8_t c = data_[pos_];
        if (c == '\\' || c == '{' || c == '}') return;
        ++pos_;
        const int digit = kHexDigit[c];
        if (digit < 0) {
            if (c > ' ') picture_.bad = true;   // blanks and line ends may separate the digits; nothing else may
            continue;
        }
        if (picture_.nibble < 0) {
            picture_.nibble = digit;
            continue;
        }
        if (picture_.data.size() >= kMaxImageBytes) {
            picture_.tooBig = true;
            std::vector<uint8_t>().swap(picture_.data);
            return;
        }
        picture_.data.push_back(static_cast<uint8_t>(picture_.nibble << 4 | digit));
        picture_.nibble = -1;
    }
}

void Reader::commitPicture(const Group& group) {
    if (!begin(group.pf)) return;
    if (counting_) return out_.missingPicture();
    const Picture picture = std::move(picture_);
    picture_ = {};
    std::span<const uint8_t> bytes = picture.data;
    std::vector<uint8_t> converted;
    ImageSize natural{};
    const wchar_t* type = nullptr;
    if (!picture.bad && !picture.tooBig && !bytes.empty() && imageBytes_ + bytes.size() <= kTotalImageBytes) {
        switch (picture.kind) {
        case 1:
            if (const auto size = pngSize(bytes); size && validImage(size->width, size->height)) {
                natural = *size;
                type = L"png";
            }
            break;
        case 2:
            if (const auto size = jpegSize(bytes); size && validImage(size->width, size->height)) {
                natural = *size;
                type = L"jpeg";
            }
            break;
        case 4:
            if (auto bmp = dibToBmp(bytes, natural)) {
                converted = std::move(*bmp);
                type = L"bmp";
            }
            break;
        case 5:
            if ((picture.bits == 24 || picture.bits == 32) && picture.planes == 1 && picture.width > 0 && picture.height > 0 &&
                validImage(static_cast<UINT>(picture.width), static_cast<UINT>(picture.height))) {
                const auto width = static_cast<uint32_t>(picture.width), height = static_cast<uint32_t>(picture.height);
                const size_t stride = size_t{width} * static_cast<size_t>(picture.bits / 8);
                const size_t row = picture.rowBytes > 0 ? static_cast<size_t>(picture.rowBytes) : stride;
                if (row >= stride && bytes.size() >= row * height) {
                    if (auto bmp = dibToBmp(deviceDib(bytes, width, height, static_cast<uint32_t>(picture.bits), row), natural)) {
                        converted = std::move(*bmp);
                        type = L"bmp";
                    }
                }
            }
            break;
        default:
            break;
        }
    }
    if (!type) return out_.missingPicture();
    if (!converted.empty()) bytes = converted;

    // the size it was placed at (twips at the picture's scale); else what the picture says (himetric for the formats
    // that have a header of their own, pixels for bitmaps); else what it is
    int64_t width = 0, height = 0;
    if (picture.goalWidth > 0) width = int64_t{picture.goalWidth} * picture.scaleX / 1500;
    if (picture.goalHeight > 0) height = int64_t{picture.goalHeight} * picture.scaleY / 1500;
    if (!width && !height) {
        const bool himetric = picture.kind == 1 || picture.kind == 2;
        if (picture.width > 0) width = (himetric ? int64_t{picture.width} * 96 / 2540 : picture.width) * picture.scaleX / 100;
        if (picture.height > 0) height = (himetric ? int64_t{picture.height} * 96 / 2540 : picture.height) * picture.scaleY / 100;
    }
    if (!width && !height) {
        width = natural.width;
        height = natural.height;
    } else if (!width) {
        width = (height * natural.width + natural.height / 2) / natural.height;
    } else if (!height) {
        height = (width * natural.height + natural.width / 2) / natural.width;
    }

    std::wstring source = L"data:image/";
    source += type;
    source += L";base64,";
    appendBase64(source, bytes);
    imageBytes_ += picture.data.size();
    out_.picture(Image{std::move(source), cssPixels(width), cssPixels(height)});
}

// The label of a list paragraph that Word did not write out: the level's template with the numbers in place.
std::wstring Reader::listLabel(const ParaFormat& format) {
    const auto over = overrides_.find(format.list);
    if (over == overrides_.end()) return {};
    const auto list = lists_.find(over->second);
    if (list == lists_.end()) return {};
    auto counter = counters_.find(format.list);
    if (counter == counters_.end()) {
        if (counters_.size() >= kMaxCounters) return {};
        Counters fresh;
        fresh.fill(-1);
        counter = counters_.emplace(format.list, fresh).first;
    }
    Counters& count = counter->second;
    const auto& levels = list->second.levels;
    const auto level = static_cast<size_t>(std::clamp(format.level, 0, 8));
    count[level] = count[level] < 0 ? levels[level].start : count[level] + 1;
    for (size_t deeper = level + 1; deeper < count.size(); ++deeper) count[deeper] = -1;   // a new item restarts the levels below
    const auto number = [&](size_t of) { return listNumber(levels[of].nfc, count[of] >= 0 ? count[of] : levels[of].start); };

    const ListLevel& own = levels[level];
    if (own.text.empty()) {
        if (own.nfc == 23) return L"\u2022";
        if (own.nfc == 255) return {};
        return number(level) + L".";
    }
    std::wstring label;
    for (const wchar_t c : own.text) {
        if (c <= 8) label += number(static_cast<size_t>(c));
        else label.push_back(c);
    }
    return label;
}
}
