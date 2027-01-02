#include "struct_flow.h"
#include "syntax.h"
#include <algorithm>
#include <cctype>
#include <cwctype>
#include <format>
#include <optional>

namespace eve::structured::flow {
namespace {
std::wstring displayLine(std::string_view line) {
    const auto wide = widen(line.substr(0, std::min<size_t>(line.size(), 1600)));
    std::wstring out;
    out.reserve(wide.size());
    for (const auto c : wide) {
        if (c == L'\t') out.append(4 - out.size() % 4, L' ');
        else out += c;
    }
    return clip(tidy(out), 400);
}
size_t lineCount(std::string_view text) {
    return static_cast<size_t>(std::ranges::count(text, '\n')) + (text.empty() || text.back() == '\n' ? 0 : 1);
}
std::string_view trimmed(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}
size_t indentOf(std::string_view s) {
    size_t n = 0;
    for (const char c : s) {
        if (c == ' ') ++n;
        else if (c == '\t') n += 4;
        else break;
    }
    return n;
}
bool wordChar(wchar_t c) noexcept { return c > 0x7f ? c >= 0xc0 : std::iswalnum(c) != 0; }
float headingScale(int level) noexcept {
    static constexpr float scales[]{1.6f, 1.35f, 1.18f, 1.06f, 1.f, 1.f};
    return scales[std::clamp(level, 1, 6) - 1];
}
float hangOf(Marker marker, int32_t number, float font) noexcept {
    return marker == Marker::list ? (number > 0 ? font * 2.f : font * 1.2f) : 0.f;
}

bool isRule(std::string_view t) {
    t = trimmed(t);
    if (t.size() < 3 || (t[0] != '-' && t[0] != '*' && t[0] != '_')) return false;
    size_t marks = 0;
    for (const char c : t) {
        if (c == t[0]) ++marks;
        else if (c != ' ' && c != '\t') return false;
    }
    return marks >= 3;
}
bool only(std::string_view t, char c) {
    t = trimmed(t);
    return !t.empty() && std::ranges::all_of(t, [&](char x) { return x == c; });
}
bool isSeparatorRow(std::string_view t) {
    t = trimmed(t);
    if (t.find('-') == t.npos || t.find('|') == t.npos) return false;
    return std::ranges::all_of(t, [](char c) { return c == '|' || c == '-' || c == ':' || c == ' ' || c == '\t'; });
}
// "- item", "* item", "1. item"; `number` is 0 for a bullet.
bool listMarker(std::string_view t, size_t& textAt, int32_t& number) {
    if (t.size() >= 2 && (t[0] == '-' || t[0] == '*' || t[0] == '+') && (t[1] == ' ' || t[1] == '\t')) {
        textAt = 2;
        number = 0;
        return true;
    }
    size_t digits = 0;
    int64_t value = 0;
    while (digits < t.size() && digits < 9 && t[digits] >= '0' && t[digits] <= '9') value = value * 10 + (t[digits++] - '0');
    if (digits && digits + 1 < t.size() && (t[digits] == '.' || t[digits] == ')') && (t[digits + 1] == ' ' || t[digits + 1] == '\t')) {
        textAt = digits + 2;
        number = static_cast<int32_t>(std::max<int64_t>(1, value));
        return true;
    }
    return false;
}
std::vector<std::string_view> tableCells(std::string_view t) {
    std::vector<std::string_view> cells;
    t = trimmed(t);
    if (!t.empty() && t.front() == '|') t.remove_prefix(1);
    size_t start = 0;
    for (size_t i = 0; i <= t.size(); ++i) {
        if (i == t.size() || (t[i] == '|' && (i == 0 || t[i - 1] != '\\'))) {
            if (i < t.size() || start < t.size()) cells.push_back(trimmed(t.substr(start, i - start)));
            start = i + 1;
        }
    }
    return cells;
}
}

void geometry(Layout& L, UINT side) {
    L.side = side;
    const auto edge = static_cast<float>(side);
    L.font = std::clamp(std::round(edge / 38.f), 10.f, 19.f);
    L.step = std::round(L.font * 1.42f);
    L.margin = std::round(L.font * .6f);
    L.gutter = std::round(L.font * 6.2f);
    L.x0 = L.margin + L.gutter;
    L.width = std::max(40.f, edge - L.x0 - L.margin);
    L.head = std::round(L.step * 1.8f);
    L.top = L.head + std::round(L.margin * .6f);
    L.capacity = std::max<size_t>(1, static_cast<size_t>((edge - L.top) / L.step));
}

std::string extensionForLanguage(std::string_view language) {
    static constexpr std::pair<std::string_view, std::string_view> table[]{
        {"python", ".py"}, {"python3", ".py"}, {"python2", ".py"}, {"py", ".py"}, {"ipython", ".py"}, {"ipython3", ".py"},
        {"javascript", ".js"}, {"js", ".js"}, {"node", ".js"}, {"typescript", ".ts"}, {"ts", ".ts"}, {"json", ".json"},
        {"r", ".r"}, {"julia", ".jl"}, {"scala", ".scala"}, {"c++", ".cpp"}, {"cpp", ".cpp"}, {"c", ".c"}, {"c#", ".cs"},
        {"csharp", ".cs"}, {"java", ".java"}, {"go", ".go"}, {"golang", ".go"}, {"rust", ".rs"}, {"ruby", ".rb"}, {"bash", ".sh"},
        {"sh", ".sh"}, {"shell", ".sh"}, {"zsh", ".sh"}, {"sql", ".sql"}, {"html", ".html"}, {"css", ".css"}, {"yaml", ".yaml"},
        {"yml", ".yaml"}, {"xml", ".xml"}, {"markdown", ".md"}, {"md", ".md"}, {"php", ".php"}, {"kotlin", ".kt"},
        {"swift", ".swift"}, {"lua", ".lua"}, {"perl", ".pl"}, {"powershell", ".ps1"}, {"pwsh", ".ps1"}, {"matlab", ".m"},
        {"octave", ".m"}, {"haskell", ".hs"}, {"diff", ".diff"}, {"toml", ".toml"}, {"ini", ".ini"}, {"dockerfile", ".dockerfile"},
        {"verilog", ".v"}, {"systemverilog", ".sv"}, {"solidity", ".sol"}, {"fortran", ".f90"}, {"pascal", ".pas"},
        {"delphi", ".pas"}, {"ada", ".ada"}, {"vhdl", ".vhd"}, {"tcl", ".tcl"}, {"awk", ".awk"}, {"coffeescript", ".coffee"},
        {"coffee", ".coffee"}, {"bicep", ".bicep"}, {"rego", ".rego"}, {"elixir", ".ex"}, {"erlang", ".erl"},
        {"clojure", ".clj"}, {"ocaml", ".ml"}, {"fsharp", ".fs"}, {"dart", ".dart"}, {"zig", ".zig"}, {"nim", ".nim"},
        {"groovy", ".groovy"}, {"protobuf", ".proto"}, {"graphql", ".graphql"}, {"terraform", ".tf"}, {"nix", ".nix"},
        {"cmake", ".cmake"}, {"latex", ".tex"}, {"scss", ".scss"}, {"less", ".less"}, {"jsx", ".jsx"}, {"tsx", ".tsx"},
        {"objective-c", ".c"}, {"objc", ".c"}, {"glsl", ".glsl"}, {"hlsl", ".hlsl"}, {"cuda", ".cu"}};
    auto name = lowered(trimmed(language));
    if (!name.empty() && name.front() == '.') return name;
    for (const auto& [key, extension] : table)
        if (name == key) return std::string(extension);
    return {};
}

// ---- inline markdown -------------------------------------------------------------------------------------------
namespace {
bool knownTag(std::wstring_view body) {
    static constexpr std::wstring_view tags[]{L"a", L"b", L"i", L"u", L"s", L"em", L"strong", L"br", L"p", L"div", L"span", L"img", L"code",
                                              L"pre", L"sub", L"sup", L"h1", L"h2", L"h3", L"h4", L"h5", L"h6", L"ul", L"ol", L"li",
                                              L"table", L"tr", L"td", L"th", L"thead", L"tbody", L"hr", L"center", L"font", L"details",
                                              L"summary", L"blockquote", L"small", L"big", L"kbd", L"mark", L"del", L"ins", L"video",
                                              L"source", L"iframe", L"figure", L"figcaption", L"section", L"article", L"style", L"script"};
    if (!body.empty() && body.front() == L'/') body.remove_prefix(1);
    size_t n = 0;
    while (n < body.size() && std::iswalnum(body[n]) && body[n] < 0x80) ++n;
    if (n == 0 || (n < body.size() && body[n] != L' ' && body[n] != L'/' && body[n] != L'\t' && body[n] != L'\n')) return false;
    std::wstring name(body.substr(0, n));
    for (auto& c : name) c = static_cast<wchar_t>(std::towlower(c));
    return std::ranges::find(tags, std::wstring_view(name)) != std::end(tags);
}
// Index of the ']' closing the '[' at `open`, or npos (nested brackets count).
size_t closingBracket(std::wstring_view in, size_t open) {
    size_t depth = 0;
    for (size_t i = open; i < in.size() && i < open + 400; ++i) {
        if (in[i] == L'\\') ++i;
        else if (in[i] == L'[') ++depth;
        else if (in[i] == L']' && --depth == 0) return i;
    }
    return std::wstring_view::npos;
}

void inlineImpl(std::wstring_view in, std::wstring& out, std::vector<Run>& runs, int depth) {
    struct Open {
        size_t at;
        size_t marks;
        uint8_t style;
        wchar_t mark;
    };
    std::vector<Open> open;
    const auto size = in.size();
    const auto add = [&](std::wstring_view s, uint8_t style) {
        if (s.empty()) return;
        if (style) runs.push_back({static_cast<uint32_t>(out.size()), static_cast<uint32_t>(s.size()), style});
        out += s;
    };
    size_t i = 0;
    while (i < size) {
        const wchar_t c = in[i];
        if (c == L'\\' && i + 1 < size && in[i + 1] < 0x80 && std::iswpunct(in[i + 1])) {
            out += in[i + 1];
            i += 2;
            continue;
        }
        if (c == L'`') {
            size_t n = 1;
            while (i + n < size && in[i + n] == L'`') ++n;
            const std::wstring fence(n, L'`');
            const auto close = in.find(fence, i + n);
            if (close != in.npos && n < 4) {
                auto inner = in.substr(i + n, close - i - n);
                if (inner.size() >= 2 && inner.front() == L' ' && inner.back() == L' ') inner = inner.substr(1, inner.size() - 2);
                add(inner, RunStyle::code);
                i = close + n;
            } else {
                out.append(n, L'`');
                i += n;
            }
            continue;
        }
        if ((c == L'!' && i + 1 < size && in[i + 1] == L'[') || c == L'[') {
            const size_t bracket = c == L'!' ? i + 1 : i;
            const auto close = closingBracket(in, bracket);
            if (close != in.npos && close + 1 < size && in[close + 1] == L'(') {
                const auto stop = in.find(L')', close + 2);
                if (stop != in.npos) {
                    const auto label = in.substr(bracket + 1, close - bracket - 1);
                    if (c == L'!') {
                        out += L'[';
                        out += label.empty() ? std::wstring_view(L"image") : label;
                        out += L']';
                    } else if (depth < 3) {
                        std::wstring inner;
                        std::vector<Run> innerRuns;
                        inlineImpl(label, inner, innerRuns, depth + 1);
                        const auto base = static_cast<uint32_t>(out.size());
                        if (!inner.empty()) runs.push_back({base, static_cast<uint32_t>(inner.size()), RunStyle::link});
                        for (auto r : innerRuns) runs.push_back({base + r.start, r.length, static_cast<uint8_t>(r.style | RunStyle::link)});
                        out += inner;
                    } else add(label, RunStyle::link);
                    i = stop + 1;
                    continue;
                }
            }
        }
        if (c == L'<') {
            if (in.substr(i, 4) == L"<!--") {
                const auto stop = in.find(L"-->", i + 4);
                i = stop == in.npos ? size : stop + 3;
                continue;
            }
            const auto stop = in.find(L'>', i + 1);
            if (stop != in.npos && stop - i < 300 && stop > i + 1) {
                const auto body = in.substr(i + 1, stop - i - 1);
                if (body.find(L"://") != body.npos && body.find(L' ') == body.npos) {
                    add(body, RunStyle::link);
                    i = stop + 1;
                    continue;
                }
                if (knownTag(body)) {
                    if (body.starts_with(L"br") || body.starts_with(L"p") || body.starts_with(L"/p") || body.starts_with(L"li") || body.starts_with(L"div")) out += L' ';
                    i = stop + 1;
                    continue;
                }
            }
        }
        if (c == L'*' || c == L'_' || c == L'~') {
            size_t n = 1;
            while (i + n < size && in[i + n] == c) ++n;
            const bool before = i > 0 && !std::iswspace(in[i - 1]);
            const bool after = i + n < size && !std::iswspace(in[i + n]);
            const bool boundsBefore = c != L'_' || i == 0 || !wordChar(in[i - 1]);
            const bool boundsAfter = c != L'_' || i + n >= size || !wordChar(in[i + n]);
            const size_t marks = c == L'~' ? (n == 2 ? 2 : 0) : std::min<size_t>(n, 3);
            if (marks && n <= 3) {
                const auto found = std::ranges::find_if(open.rbegin(), open.rend(), [&](const Open& o) { return o.mark == c && o.marks == marks; });
                if (found != open.rend() && before && boundsAfter) {
                    const auto from = static_cast<size_t>(std::distance(found, open.rend()) - 1);
                    const auto o = open[from];
                    // The opening marker was kept as literal text until a closer turned up; remove it now.
                    out.erase(o.at, o.marks);
                    for (auto& r : runs)
                        if (r.start >= o.at + o.marks) r.start -= static_cast<uint32_t>(o.marks);
                    if (out.size() > o.at) runs.push_back({static_cast<uint32_t>(o.at), static_cast<uint32_t>(out.size() - o.at), o.style});
                    open.resize(from);
                    i += n;
                    continue;
                }
                if (after && boundsBefore && open.size() < 16 && in.find(std::wstring(marks, c), i + n) != in.npos) {
                    const auto style = static_cast<uint8_t>(c == L'~' ? RunStyle::strike
                                                                      : (marks == 1 ? RunStyle::italic : (marks == 2 ? RunStyle::bold : RunStyle::bold | RunStyle::italic)));
                    open.push_back({out.size(), marks, style, c});
                    out.append(n, c);
                    i += n;
                    continue;
                }
            }
            out.append(n, c);
            i += n;
            continue;
        }
        out += c;
        ++i;
    }
}
}
void inlineStyle(std::wstring_view in, std::wstring& out, std::vector<Run>& runs) { inlineImpl(in, out, runs, 0); }

// ---- builder ---------------------------------------------------------------------------------------------------
Builder::Builder(Layout& layout, Language language, std::string_view codeExtension)
    : L(layout), language_(language), extension_(codeExtension) {}

void Builder::push(Row row) {
    if (L.rows.size() >= kMaxRows) {
        L.truncated = true;
        return;
    }
    L.rows.push_back(row);
}
uint32_t Builder::addLine(std::wstring_view text, std::span<const Run> runs, std::span<const syntax::Span> spans) {
    Line l;
    l.at = static_cast<uint32_t>(L.pool.size());
    l.length = static_cast<uint32_t>(text.size());
    l.runAt = static_cast<uint32_t>(L.runs.size());
    l.runCount = static_cast<uint32_t>(runs.size());
    l.spanAt = static_cast<uint32_t>(L.spans.size());
    l.spanCount = static_cast<uint32_t>(spans.size());
    L.pool += text;
    L.runs.insert(L.runs.end(), runs.begin(), runs.end());
    L.spans.insert(L.spans.end(), spans.begin(), spans.end());
    L.lines.push_back(l);
    return static_cast<uint32_t>(L.lines.size() - 1);
}
void Builder::note(size_t hidden) {
    if (!hidden) return;
    const auto id = addLine(std::format(L"… {} {}", hidden, language_.text(L"more items")));
    push({.kind = Kind::note, .line = id, .to = L.lines[id].length});
}

void Builder::code(std::string_view source, int32_t count) {
    syntax::Lexer lexer(syntax::grammarFor(extension_));
    const auto parts = splitLines(source, kCodeLines);
    std::vector<syntax::Span> found;
    bool first = true;
    for (const auto part : parts) {
        if (full()) break;
        const auto text = displayLine(part);
        found.clear();
        lexer.line(text, found);
        Row row{.kind = Kind::code, .line = addLine(text, {}, found)};
        row.to = L.lines[row.line].length;
        if (first) {
            row.marker = Marker::in;
            row.number = count;
        }
        first = false;
        push(row);
    }
    if (first) push({.kind = Kind::code, .marker = Marker::in, .number = count, .line = addLine(L"")});
    if (const auto total = lineCount(source); total > parts.size()) note(total - parts.size());
}

void Builder::fenceLine(std::wstring_view text, std::span<const syntax::Span> spans) {
    const auto id = addLine(text, {}, spans);
    push({.kind = Kind::fence, .line = id, .to = L.lines[id].length});
}

void Builder::lines(std::string_view text, Kind kind, Marker marker, int32_t number, size_t cap, uint8_t flags) {
    const auto parts = splitLines(text, cap);
    bool first = true;
    for (const auto part : parts) {
        if (full()) break;
        const auto id = addLine(displayLine(part));
        Row row{.kind = kind, .flags = flags, .line = id, .to = L.lines[id].length};
        if (first) {
            row.marker = marker;
            row.number = number;
        }
        first = false;
        push(row);
    }
    if (first) push({.kind = kind, .flags = flags, .marker = marker, .number = number, .line = addLine(L"")});
    if (const auto total = lineCount(text); total > parts.size()) note(total - parts.size());
}

void Builder::error(std::string_view headline, std::string_view traceback) {
    const auto id = addLine(displayLine(headline));
    push({.kind = Kind::error, .flags = fBold, .line = id, .to = L.lines[id].length});
    if (!traceback.empty()) lines(traceback, Kind::error, Marker::none, -1, kTraceLines);
}

void Builder::placeholder(std::string_view text, Marker marker, int32_t number) {
    const auto id = addLine(displayLine(text));
    push({.kind = Kind::out, .flags = fFaint, .marker = marker, .number = number, .line = id, .to = L.lines[id].length});
}

void Builder::image(uint32_t item, UINT width, UINT height, Marker marker, int32_t number) {
    L.boxes.push_back({item, width, height});
    const auto parts = static_cast<uint16_t>(std::clamp<UINT>(static_cast<UINT>(std::ceil(static_cast<float>(height) / L.step)), 1, 4096));
    for (uint16_t p = 0; p < parts && !full(); ++p) {
        Row row{.kind = Kind::image, .part = p, .parts = parts, .line = static_cast<uint32_t>(L.boxes.size() - 1)};
        if (!p) {
            row.marker = marker;
            row.number = number;
        }
        push(row);
    }
}

void Builder::wrapped(std::string_view utf8, uint8_t level, Marker marker, int32_t number, bool quote, int heading, uint8_t flags) {
    std::wstring text;
    std::vector<Run> runs;
    inlineStyle(tidy(widen(utf8.substr(0, 16384))), text, runs);
    const float em = L.font, hang = hangOf(marker, number, em);
    const float scale = heading ? headingScale(heading) : 1.f;
    const float indentPx = static_cast<float>(level) * em * 1.5f + hang + (quote ? em * .8f : 0.f);
    const auto pieces = wrapProportional(text, std::max(L.width - indentPx, em * 4) * .97f, em * scale, heading != 0 || (flags & fBold), 400);
    const auto id = addLine(text, runs);
    const uint16_t partCount = heading && heading <= 2 ? 2 : 1;
    const auto indent = static_cast<uint8_t>(std::min(255.f, std::ceil(indentPx / (em / 4))));
    for (size_t k = 0; k < pieces.size() && !full(); ++k) {
        for (uint16_t part = 0; part < partCount; ++part) {
            Row row{.kind = heading ? Kind::heading : Kind::prose, .flags = flags, .indent = indent, .part = part, .parts = partCount,
                    .line = id, .from = static_cast<uint32_t>(pieces[k].first), .to = static_cast<uint32_t>(pieces[k].second)};
            if (quote) row.flags |= fQuote;
            if (heading) {
                row.number = heading;
                if (heading <= 2 && k + 1 == pieces.size() && part + 1 == partCount) row.flags |= fUnderline;
            }
            if (k == 0 && part == 0 && marker != Marker::none) {
                row.marker = marker;
                row.number = number;
            }
            push(row);
        }
    }
}

void Builder::heading(std::string_view text, int level) { wrapped(text, 0, Marker::none, -1, false, std::clamp(level, 1, 6), 0); }

void Builder::markdown(std::string_view source) {
    const auto all = splitLines(source, kProseLines);
    struct Pending {
        std::string text;
        size_t lines = 0;
        int32_t number = -1;   // list number (0 = bullet); -1 for a paragraph
        uint8_t level = 0;
        bool quote = false, active = false;
    } pending;
    enum class Block { none, paragraph, heading, list, fence, table, rule, quote } previous = Block::none;
    const auto begin = [&](Block b) {
        const bool joins = previous == b && (b == Block::list || b == Block::table || b == Block::quote || b == Block::fence);
        if (previous != Block::none && previous != Block::heading && !joins) blank();
        previous = b;
    };
    const auto flush = [&] {
        if (!pending.active) return;
        const bool list = pending.number >= 0;
        begin(list ? Block::list : (pending.quote ? Block::quote : Block::paragraph));
        wrapped(pending.text, pending.level, list ? Marker::list : Marker::none, pending.number, pending.quote, 0, 0);
        pending = {};
    };
    const auto append = [&](std::string_view text) {
        if (pending.text.size() < 16384) {
            if (!pending.text.empty()) pending.text += ' ';
            pending.text += text;
        }
        ++pending.lines;
    };
    bool fenced = false, table = false;
    char fenceChar = 0;
    size_t fenceLength = 0;
    std::optional<syntax::Lexer> fenceLexer;
    std::vector<syntax::Span> found;
    for (size_t i = 0; i < all.size() && !full(); ++i) {
        const auto line = all[i];
        const auto t = trimmed(line);
        if (fenced) {
            size_t n = 0;
            while (n < t.size() && t[n] == fenceChar) ++n;
            if (n >= fenceLength && n == t.size()) {
                fenced = false;
                continue;
            }
            const auto text = displayLine(line);
            found.clear();
            if (fenceLexer) fenceLexer->line(text, found);
            fenceLine(text, found);
            continue;
        }
        if (t.empty()) {
            flush();
            table = false;
            continue;
        }
        if (indentOf(line) < 4 && (t.starts_with("```") || t.starts_with("~~~"))) {
            flush();
            begin(Block::fence);
            fenceChar = t[0];
            fenceLength = 0;
            while (fenceLength < t.size() && t[fenceLength] == fenceChar) ++fenceLength;
            auto info = trimmed(t.substr(fenceLength));
            info = info.substr(0, info.find_first_of(" \t{"));
            fenceLexer.emplace(syntax::grammarFor(extensionForLanguage(info)));
            fenced = true;
            continue;
        }
        if (indentOf(line) < 4 && t[0] == '#') {
            size_t hashes = 0;
            while (hashes < t.size() && t[hashes] == '#') ++hashes;
            if (hashes <= 6 && (hashes == t.size() || t[hashes] == ' ' || t[hashes] == '\t')) {
                flush();
                begin(Block::heading);
                auto text = trimmed(t.substr(hashes));
                auto end = text.size();
                while (end && text[end - 1] == '#') --end;
                if (end == 0 || (end < text.size() && text[end - 1] == ' ')) text = trimmed(text.substr(0, end));
                wrapped(text, 0, Marker::none, -1, false, static_cast<int>(hashes), 0);
                table = false;
                continue;
            }
        }
        if (pending.active && pending.number < 0 && !pending.quote && (only(t, '=') || only(t, '-'))) {
            const int level = only(t, '=') ? 1 : 2;
            const auto text = std::move(pending.text);
            pending = {};
            begin(Block::heading);
            wrapped(text, 0, Marker::none, -1, false, level, 0);
            continue;
        }
        if (isRule(t)) {
            flush();
            begin(Block::rule);
            push({.kind = Kind::rule});
            table = false;
            continue;
        }
        if (table || (t.find('|') != t.npos && i + 1 < all.size() && isSeparatorRow(all[i + 1]))) {
            if (t.find('|') == t.npos) table = false;
            else {
                flush();
                begin(Block::table);
                const bool header = !table;
                if (header) ++i;   // the separator row
                table = true;
                std::string joined;
                for (const auto cell : tableCells(t)) {
                    if (!joined.empty()) joined += "  \xe2\x94\x82  ";
                    joined += cell;
                }
                wrapped(joined, 0, Marker::none, -1, false, 0, header ? fBold : 0);
                continue;
            }
        }
        if (t[0] == '>') {
            auto body = t;
            while (!body.empty() && body[0] == '>') body = trimmed(body.substr(1));
            if (body.empty()) {
                flush();
                continue;
            }
            if (!(pending.active && pending.quote)) {
                flush();
                pending.active = pending.quote = true;
            }
            append(body);
            continue;
        }
        size_t textAt = 0;
        int32_t number = 0;
        if (listMarker(t, textAt, number)) {
            flush();
            pending.active = true;
            pending.number = number;
            pending.level = static_cast<uint8_t>(std::min<size_t>(indentOf(line) / 2, 5));
            auto item = trimmed(t.substr(textAt));
            std::string text(item);
            if (text.starts_with("[ ] ")) text = "\xe2\x98\x90 " + text.substr(4);
            else if (text.starts_with("[x] ") || text.starts_with("[X] ")) text = "\xe2\x98\x91 " + text.substr(4);
            append(text);
            continue;
        }
        if (!pending.active) {
            flush();
            pending.active = true;
        } else if (pending.quote) {
            flush();
            pending.active = true;
        }
        append(t);
    }
    flush();
    if (const auto total = lineCount(source); total > all.size()) note(total - all.size());
}

// ---- drawing ---------------------------------------------------------------------------------------------------
namespace {
std::wstring_view slice(const Layout& L, const Line& line, uint32_t from, uint32_t to) {
    from = std::min(from, line.length);
    to = std::clamp(to, from, line.length);
    return std::wstring_view(L.pool).substr(line.at + from, to - from);
}
std::vector<Run> runsFor(const Layout& L, const Line& line, uint32_t from, uint32_t to) {
    std::vector<Run> out;
    for (uint32_t k = 0; k < line.runCount; ++k) {
        const auto& r = L.runs[line.runAt + k];
        const uint32_t begin = std::max(r.start, from), end = std::min(r.start + r.length, to);
        if (begin < end) out.push_back({begin - from, end - begin, r.style});
    }
    return out;
}
}

void drawRow(Painter& p, const Layout& L, const Row& r, float y, const BitmapSource& bitmap) {
    const auto& pal = p.pal;
    const float step = L.step, em = L.font, right = static_cast<float>(L.side) - L.margin;
    const float textY = y + (step - em * 1.36f) / 2, padX = em * .6f;
    const auto prompt = [&] {
        if (r.marker != Marker::in && r.marker != Marker::out) return;
        const bool in = r.marker == Marker::in;
        const auto label = r.number >= 0 ? std::format(L"{}[{}]:", in ? L"In " : L"Out", r.number) : std::format(L"{}[ ]:", in ? L"In " : L"Out");
        p.text(label, L.margin, textY, L.gutter - em * .5f, step, in ? pal.prompt : pal.output, Align::right, em * .88f, false, false);
    };
    const Line* line = (r.kind != Kind::gap && r.kind != Kind::rule && r.kind != Kind::image) ? &L.lines[r.line] : nullptr;
    switch (r.kind) {
    case Kind::gap: break;
    case Kind::rule: p.line(L.x0, y + step / 2, right, y + step / 2, pal.rule, 1.f); break;
    case Kind::prose: {
        const float x = L.x0 + static_cast<float>(r.indent) * em / 4;
        if (r.flags & fQuote) p.fill(L.x0 + em * .2f, y, L.x0 + em * .2f + 3, y + step, pal.rule);
        if (r.marker == Marker::list) {
            const float hang = hangOf(Marker::list, r.number, em);
            if (r.number > 0) p.text(std::format(L"{}.", r.number), x - hang, textY, hang - em * .3f, step, pal.faint, Align::right, 0, false, false);
            else p.text(r.indent < 6 ? L"\u2022" : L"\u25e6", x - hang, textY, hang - em * .3f, step, pal.faint, Align::right, 0, false, false);
        }
        const auto runs = runsFor(L, *line, r.from, r.to);
        p.text(slice(L, *line, r.from, r.to), x, textY, right - x, step, (r.flags & fFaint) ? pal.faint : pal.text, Align::left, 0,
               (r.flags & fBold) != 0, false, runs);
        break;
    }
    case Kind::heading: {
        const float scale = headingScale(r.number), size = em * scale;
        const float x = L.x0 + static_cast<float>(r.indent) * em / 4;
        const float block = step * static_cast<float>(r.parts);
        p.clipTo(x, y, right, y + step);
        const auto runs = runsFor(L, *line, r.from, r.to);
        p.text(slice(L, *line, r.from, r.to), x, y - static_cast<float>(r.part) * step + (block - size * 1.36f) / 2, right - x, block, pal.text,
               Align::left, size, true, false, runs);
        p.unclip();
        if (r.flags & fUnderline) p.line(x, y + step - 2, right, y + step - 2, pal.rule, 1.f);
        break;
    }
    case Kind::code:
    case Kind::fence: {
        p.fill(L.x0, y, right, y + step, pal.panel);
        p.fill(L.x0, y, L.x0 + 3, y + step, pal.accent, r.kind == Kind::code ? .8f : .35f);
        prompt();
        const auto text = slice(L, *line, 0, line->length);
        p.fixed(text, L.x0 + padX, y + (step - em * 1.32f) / 2, right - L.x0 - padX * 1.5f, step, pal.text, 0,
                std::span<const syntax::Span>(L.spans).subspan(line->spanAt, line->spanCount));
        break;
    }
    case Kind::out:
    case Kind::err:
    case Kind::error: {
        if (r.kind == Kind::err) p.fill(L.x0, y, right, y + step, pal.stderrTint);
        if (r.kind == Kind::error) p.fill(L.x0, y, right, y + step, pal.errorTint);
        prompt();
        const auto color = r.kind == Kind::error ? pal.bad : ((r.flags & fFaint) ? pal.faint : pal.text);
        p.fixed(slice(L, *line, 0, line->length), L.x0 + padX, y + (step - em * 1.32f) / 2, right - L.x0 - padX * 1.5f, step, color);
        break;
    }
    case Kind::image: {
        prompt();
        const auto& box = L.boxes[r.line];
        const float x = L.x0 + padX;
        const float top = static_cast<float>(r.part) * step, bottom = std::min(static_cast<float>(box.height), top + step);
        if (bottom <= top) break;
        const float w = static_cast<float>(box.width);
        p.fill(x, y, x + w, y + (bottom - top), 0xffffff);
        if (auto* bmp = bitmap(r.line)) {
            p.canvas.target->DrawBitmap(bmp, D2D1::RectF(x, y, x + w, y + (bottom - top)), 1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR,
                                        D2D1::RectF(0, top, w, bottom));
        } else {
            p.frame(x + .5f, y, x + w - .5f, y + (bottom - top), pal.rule, 1.f);
        }
        break;
    }
    case Kind::note:
        p.text(slice(L, *line, 0, line->length), L.x0 + padX, textY, right - L.x0, step, pal.faint, Align::left, 0, false, true);
        break;
    }
}

void drawScrollThumb(Painter& p, const Layout& L, size_t first, size_t visible, size_t total) {
    if (!total || visible >= total) return;
    const float top = L.top, bottom = static_cast<float>(L.side) - L.margin * .5f, height = bottom - top;
    const float thumb = std::max(18.f, height * static_cast<float>(visible) / static_cast<float>(total));
    const float at = top + (height - thumb) * static_cast<float>(first) / static_cast<float>(total - visible);
    const float x = static_cast<float>(L.side) - 5.f;
    p.rounded(x, at, x + 3.f, at + thumb, 1.5f, p.pal.faint, .55f);
}
}
