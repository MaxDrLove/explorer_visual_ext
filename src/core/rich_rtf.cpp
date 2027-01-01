#include "rich_rtf.h"
#include "rich_rtf_read.h"

namespace eve::rich {
namespace {
constexpr size_t kHeaderWindow = 1024;   // "{\rtf" must start within this many bytes
constexpr size_t kMaxPlainDepth = 256;

constexpr bool isLetter(uint8_t c) noexcept {
    const auto lower = static_cast<uint8_t>(c | 0x20);
    return lower >= 'a' && lower <= 'z';
}
constexpr bool isDigit(uint8_t c) noexcept { return c >= '0' && c <= '9'; }
constexpr int hexValue(uint8_t c) noexcept {
    if (isDigit(c)) return c - '0';
    const auto lower = static_cast<uint8_t>(c | 0x20);
    return lower >= 'a' && lower <= 'f' ? lower - 'a' + 10 : -1;
}

// The "{" of "{\rtf" in the first KiB (a BOM, a mail header or other junk may precede it), or npos.
size_t findHeader(std::span<const uint8_t> input) noexcept {
    const size_t limit = std::min(input.size(), kHeaderWindow);
    for (size_t i = 0; i < limit; ++i) {
        if (input[i] != '{') continue;
        size_t at = i + 1;
        while (at < limit && (input[at] == ' ' || input[at] == '\t' || input[at] == '\r' || input[at] == '\n')) ++at;
        if (at + 4 <= input.size() && input[at] == '\\' && (input[at + 1] | 0x20) == 'r' && (input[at + 2] | 0x20) == 't' &&
            (input[at + 3] | 0x20) == 'f' && (at + 4 == input.size() || !isLetter(input[at + 4])))
            return i;
    }
    return std::string_view::npos;
}

// One reading of the document: the reader reports to the builder, which shapes the tree.
struct Pass {
    rtf::Resources resources;
    rtf::Builder builder;
    rtf::Reader reader;
    Pass(std::span<const uint8_t> input, bool counting, int bodySize)
        : builder(resources, counting, bodySize), reader(input, resources, builder, counting) {}
};

// Destinations that hold no text of the document, whose groups the plain reader leaves out.
bool isTextless(rtf::Op op) noexcept {
    using rtf::Op;
    switch (op) {
    case Op::Skip: case Op::FontTbl: case Op::ColorTbl: case Op::StyleSheet: case Op::Info: case Op::ListTable:
    case Op::ListOverrides: case Op::Pict: case Op::FldInst: case Op::ListText: case Op::Bkmk: case Op::Sp: case Op::Upr:
        return true;
    default:
        return false;
    }
}

// The last resort for a document whose structure the reader could not follow: the words that are not in a destination,
// one paragraph per \par. Returns nothing if there are none.
std::optional<Tree> plainText(std::span<const uint8_t> input) {
    struct State {
        bool mute{};
        uint8_t uc{1};
    };
    using rtf::Op;
    rtf::Resources resources;
    rtf::Builder builder(resources, false, 0);
    rtf::ByteDecoder decoder;
    const rtf::CharFormat charFormat;
    const rtf::ParaFormat paraFormat;
    std::vector<State> stack{State{}};
    std::wstring text;
    int codePage = 1252;
    bool codePageNamed = false;
    unsigned skip = 0;
    bool first = false;      // nothing was read in the group yet: a destination word may still make it a skipped one
    size_t overflow = 0;     // groups opened beyond kMaxPlainDepth: their text is dropped
    const auto flush = [&] {
        if (!text.empty()) {
            rtf::cleanText(text);
            if (!text.empty()) builder.text(text, charFormat);
            text.clear();
        }
        decoder.drop();
    };
    const auto paragraph = [&] {
        flush();
        builder.endParagraph(paraFormat);
    };

    const size_t size = input.size();
    size_t i = 0;
    while (i < size && !builder.full()) {
        const uint8_t c = input[i++];
        if (c == '{') {
            flush();
            if (stack.size() >= kMaxPlainDepth) ++overflow; else stack.push_back(stack.back());
            first = true;
            skip = 0;
            continue;
        }
        if (c == '}') {
            flush();
            if (overflow) --overflow; else if (stack.size() > 1) stack.pop_back();
            first = false;
            skip = 0;
            continue;
        }
        State& state = stack.back();
        const bool muted = state.mute || overflow != 0;
        if (c != '\\') {
            first = false;
            if (c < 0x20) {
                if (c == '\t' && !muted) {
                    flush();
                    builder.tab();
                }
                continue;
            }
            if (skip) {
                --skip;
                continue;
            }
            if (muted) continue;
            if (c < 0x80 && !decoder.pending()) text.push_back(static_cast<wchar_t>(c));
            else decoder.feed(codePage, c, text);
            continue;
        }
        if (i >= size) break;
        const bool atStart = first;
        first = false;
        if (!isLetter(input[i])) {
            const uint8_t symbol = input[i++];
            switch (symbol) {
            case '*':
                if (atStart) state.mute = true;
                skip = 0;
                break;
            case '\\': case '{': case '}':
                if (skip) --skip;
                else if (!muted) text.push_back(static_cast<wchar_t>(symbol));
                break;
            case '\'':
                if (i + 1 < size && hexValue(input[i]) >= 0 && hexValue(input[i + 1]) >= 0) {
                    const auto byte = static_cast<uint8_t>(hexValue(input[i]) * 16 + hexValue(input[i + 1]));
                    i += 2;
                    if (skip) --skip;
                    else if (!muted) decoder.feed(codePage, byte, text);
                }
                break;
            case '~':
                if (skip) --skip;
                else if (!muted) text.push_back(0x00A0);
                break;
            case '\r':
            case '\n':
                skip = 0;
                if (!muted) paragraph();
                break;
            default:
                skip = 0;
                break;
            }
            continue;
        }
        const size_t start = i;
        while (i < size && isLetter(input[i])) ++i;
        const std::string_view name(reinterpret_cast<const char*>(input.data() + start), i - start);
        bool has = false;
        int param = 0;
        if (i < size) {
            const bool negative = input[i] == '-';
            size_t at = i + (negative ? 1 : 0);
            if (at < size && isDigit(input[at])) {
                int64_t value = 0;
                for (; at < size && isDigit(input[at]); ++at)
                    if (value < 3'000'000'000) value = value * 10 + (input[at] - '0');
                param = static_cast<int>(std::min<int64_t>(value, 2'000'000'000));
                if (negative) param = -param;
                has = true;
                i = at;
            }
        }
        if (i < size && input[i] == ' ') ++i;
        skip = 0;
        const rtf::Word* word = name.size() <= 32 ? rtf::findWord(name) : nullptr;
        if (!word) continue;
        if (word->op == Op::Bin) {   // raw bytes, whatever they look like
            if (has && param > 0) i += std::min(static_cast<size_t>(param), size - i);
            continue;
        }
        if (atStart && isTextless(word->op)) {
            state.mute = true;
            continue;
        }
        if (muted) continue;
        switch (word->op) {
        case Op::Par: case Op::Sect: case Op::Row: case Op::Cell: case Op::NestCell:
            paragraph();
            break;
        case Op::Line:
            flush();
            builder.lineBreak();
            break;
        case Op::Tab:
            flush();
            builder.tab();
            break;
        case Op::Char:
            text.push_back(static_cast<wchar_t>(word->arg));
            break;
        case Op::Uc:
            state.uc = static_cast<uint8_t>(std::clamp(has ? param : 0, 0, 10));
            break;
        case Op::U:
            if (has) {
                text.push_back(static_cast<wchar_t>((param < 0 ? param + 65536 : param) & 0xFFFF));
                skip = state.uc;
            }
            break;
        case Op::AnsiCpg:
            if (has && rtf::knownCodePage(param)) {
                codePage = param;
                codePageNamed = true;
            }
            break;
        case Op::CodePage:
            if (!(word->arg == 1252 && codePageNamed) && rtf::knownCodePage(word->arg)) codePage = word->arg;
            break;
        default:
            break;
        }
    }
    paragraph();
    if (!builder.hasContent()) return std::nullopt;
    builder.finish(paraFormat);
    return builder.take();
}
}

Result<Tree> parseRtf(Bytes bytes) {
    try {
        bool cut = false;
        if (bytes.size() > kMaxRtfInput) {
            bytes = bytes.first(kMaxRtfInput);
            cut = true;
        }
        std::span<const uint8_t> input(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
        const size_t start = findHeader(input);
        if (start == std::string_view::npos) return fail("not an RTF document");
        input = input.subspan(start);

        // The first pass only counts the text of each size, so that the second can give sizes relative to the body text.
        int bodySize = 0;
        {
            Pass counting(input, true, 0);
            counting.reader.run();
            bodySize = counting.builder.dominantSize();
        }
        Pass pass(input, false, bodySize);
        pass.reader.run();
        Tree tree;
        if (pass.builder.hasContent()) {
            tree = pass.builder.take();
            tree.title = pass.reader.title();
        } else if (auto plain = plainText(input)) {
            tree = std::move(*plain);
        } else {
            tree = pass.builder.take();
            tree.title = pass.reader.title();
        }
        tree.truncated = tree.truncated || cut;
        return tree;
    } catch (const std::bad_alloc&) {
        return fail("out of memory", E_OUTOFMEMORY);
    } catch (...) {
        return fail("the RTF document could not be read", E_FAIL);
    }
}
}
