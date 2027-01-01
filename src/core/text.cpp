#include "graphics.h"
#include <cwctype>

namespace eve {
namespace {
using View = std::wstring_view;
struct Text {
    std::wstring content;
    std::wstring encoding;
};
Result<Text> decode(Bytes data) {
    auto bytes = chars(data);
    Text t;
    if (bytes.starts_with("\xff\xfe") || bytes.starts_with("\xfe\xff")) {
        if (data.size() % 2) return fail("Truncated UTF-16");
        const bool le = octet(data, 0) == 255;
        t.encoding = le ? L"UTF-16LE" : L"UTF-16BE";
        t.content.resize(data.size() / 2 - 1);
        for (size_t i = 0; i < t.content.size(); ++i)
            t.content[i] = static_cast<wchar_t>(number(data, 2 + i * 2, 2, le));
    } else {
        const bool bom = bytes.starts_with("\xef\xbb\xbf");
        if (bom) bytes.remove_prefix(3);
        t.encoding = bom ? L"UTF-8 BOM" : L"UTF-8";
        const auto n = static_cast<int>(bytes.size());
        const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), n, nullptr, 0);
        if (!length) return fail("Invalid UTF-8");
        t.content.resize(length);
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), n, t.content.data(), length))
            return fail("Cannot decode UTF-8", HRESULT_FROM_WIN32(GetLastError()));
    }
    if (t.content.empty() || t.content.contains(L'\0')) return fail("Empty or binary text");
    for (size_t i = 0; i < t.content.size(); ++i)
        if (t.content[i] == L'\r' && (i + 1 == t.content.size() || t.content[i + 1] != L'\n'))
            t.content[i] = L'\n';
    return t;
}
struct Typesetter {
    Canvas& canvas;
    wil::com_ptr<IDWriteFactory> factory;
    wil::com_ptr<IDWriteTextFormat> format;
    enum Ink { plain, faint, keyword, literal, comment, badge };
    wil::com_ptr<ID2D1SolidColorBrush> inks[6];
    Typesetter(Canvas& c, float size, bool light, Language language) : canvas(c) {
        THROW_IF_FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(factory.put())));
        THROW_IF_FAILED(factory->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, language.locale().c_str(), format.put()));
        THROW_IF_FAILED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
        canvas.target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        constexpr UINT colors[][6]{{0xe1e8f3,0x90a2be,0x83beff,0xffc88c,0x79cc99,0xffffff},
                                   {0x152333,0x687888,0x005cb5,0x984013,0x147447,0xffffff}};
        for (size_t i = 0; i < std::size(inks); ++i)
            THROW_IF_FAILED(canvas.target->CreateSolidColorBrush(D2D1::ColorF(colors[light][i]), inks[i].put()));
    }
    void draw(View s, float x, float y, float w, float h, Ink color = plain, bool highlight = false) {
        if (s.empty() || w <= 0 || h <= 0) return;
        s = s.substr(0, 320);
        wil::com_ptr<IDWriteTextLayout> layout;
        THROW_IF_FAILED(factory->CreateTextLayout(s.data(), static_cast<UINT>(s.size()),
            format.get(), w, h, layout.put()));
        if (highlight) for (UINT i = 0; i < s.size();) {
            const auto start = i;
            const auto c = s[i++];
            Ink ink = plain;
            if (c == L'#' || (c == L'/' && i < s.size() && s[i] == L'/') || s.substr(start).starts_with(L"--")) {
                ink = comment;
                i = static_cast<UINT>(s.size());
            } else if (c == L'\'' || c == L'"' || c == L'`') {
                ink = literal;
                while (i < s.size()) {
                    const auto v = s[i++];
                    if (v == c) break;
                    if (v == L'\\' && i < s.size()) ++i;
                }
            } else if (iswalnum(c) || c == L'_') {
                while (i < s.size() && (iswalnum(s[i]) || s[i] == L'_')) ++i;
                static constexpr View words[]{L"if",L"else",L"for",L"while",L"let",L"const",L"return",
                    L"auto",L"bool",L"int",L"void",L"import",L"class",L"public",L"function",L"def",L"fn",
                    L"true",L"false",L"null",L"var",L"SELECT",L"FROM",L"WHERE",L"struct",L"using",L"new"};
                if (iswdigit(c)) ink = literal;
                else if (std::ranges::contains(words, s.substr(start, i - start))) ink = keyword;
            }
            if (ink != plain)
                THROW_IF_FAILED(layout->SetDrawingEffect(inks[ink].get(), {start, i - start}));
        }
        canvas.target->DrawTextLayout({x,y}, layout.get(), inks[color].get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
};
struct Table {
    wchar_t delimiter{};
    size_t columns{};
};
Table detectTable(std::string_view extension, View content) {
    if (extension != ".csv" && extension != ".tsv") return {};
    size_t commas{}, semicolons{}, tabs{};
    bool quoted = false;
    for (auto c : content) {
        if (c == L'"') quoted = !quoted;
        if (quoted) continue;
        if (c == L'\n') break;
        if (c == L',') ++commas;
        if (c == L';') ++semicolons;
        if (c == L'\t') ++tabs;
    }
    if (extension == ".tsv") return {L'\t', tabs + 1};
    if (semicolons > commas) return {L';', semicolons + 1};
    return {L',', commas + 1};
}
std::wstring cell(View& row, wchar_t delimiter) {
    bool quoted = false;
    std::wstring result;
    while (!row.empty()) {
        auto c = row.front();
        row.remove_prefix(1);
        if (c == delimiter && !quoted) break;
        if (c == L'"') {
            if (quoted && row.starts_with(L'"')) row.remove_prefix(1);
            else { quoted = !quoted; continue; }
        }
        if (result.size() < 320) result += c;
    }
    return result;
}
Result<Bitmap> draw(const Document& doc, UINT side, bool preview) {
    auto text = decode(doc.data);
    if (!text) return std::unexpected(text.error());
    Canvas canvas(side);
    const bool light = lightTheme();
    const auto edge = static_cast<float>(side);
    const float font = preview ? std::clamp(edge / 38, 10.f, 19.f) : std::max(5.f, edge / 15);
    const float step = font * 1.42f, margin = font * .45f;
    Typesetter print(canvas, font, light, doc.language);
    canvas.fill({0,0,edge,edge}, light ? 0xf7f9fc : 0x151d29);
    View remaining = text->content;
    const auto table = detectTable(doc.extension, remaining);
    const float bottom = preview ? edge : edge - step;
    size_t lineNumber = 1;
    for (float y = margin; y < bottom && !remaining.empty(); y += step, ++lineNumber) {
        View line = remaining.substr(0, remaining.find(L'\n'));
        remaining.remove_prefix(std::min(remaining.size(), line.size() + 1));
        if (line.ends_with(L'\r')) line.remove_suffix(1);
        if (table.delimiter) {
            const float width = edge / static_cast<float>(std::min<size_t>(table.columns, preview ? 4 : 3));
            const UINT rule = light ? 0xc5d2e1 : 0x3b4d62;
            if (lineNumber == 1) canvas.fill({0,y,edge,y+step}, light ? 0xdceaff : 0x273956);
            canvas.fill({0,y+step-1,edge,y+step}, rule);
            for (float x = 0; x < edge; x += width) {
                canvas.fill({x,y,x+1,y+step}, rule);
                auto value = cell(line, table.delimiter);
                print.draw(value, x+margin, y, width-margin, step, lineNumber == 1 ? Typesetter::keyword : Typesetter::plain);
            }
        } else {
            const float gutter = font * (preview ? 2.8f : 1.9f);
            print.draw(std::to_wstring(lineNumber), margin, y, gutter-margin, step, Typesetter::faint);
            print.draw(line, gutter, y, edge-gutter-margin, step, Typesetter::plain, true);
        }
    }
    if (!preview) {
        std::wstring badge(doc.extension.begin() + 1, doc.extension.end());
        for (auto& c : badge) c = static_cast<wchar_t>(towupper(c));
        const float x = std::max(0.f, edge - font * (.62f * static_cast<float>(badge.size()) + 1));
        canvas.fill({x,bottom,edge,edge}, 0x1968bc);
        print.draw(badge, x+margin, bottom, edge-x, step, Typesetter::badge);
    }
    return canvas.finish();
}
class CodeTextHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "CodeTextHandler"; }
    std::span<const std::string_view> extensions() const noexcept override {
        static constexpr std::string_view list[]{".md",".json",".jsonl",".yaml",".yml",".toml",".env",
            ".csv",".tsv",".sql",".c",".cpp",".cc",".h",".hpp",".rs",".py",".js",".ts",".tsx",".cs",
            ".go",".java",".ps1",".sh",".bat",".cmake",".srt",".vtt"};
        return list;
    }
    bool probe(std::string_view, Bytes data) const override {
        auto s = chars(data);
        if (s.starts_with("\xff\xfe") || s.starts_with("\xfe\xff")) return s.size() % 2 == 0;
        return !s.contains('\0') && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
            static_cast<int>(s.size()), nullptr, 0) > 0;
    }
    Result<Bitmap> render_thumbnail(const Document& d, UINT side) const override { return draw(d, side, false); }
    Result<Bitmap> render_preview(const Document& d, UINT side) const override { return draw(d, side, true); }
    Result<Properties> read_properties(const Document& doc) const override {
        auto t = decode(doc.data);
        if (!t) return std::unexpected(t.error());
        const size_t n = std::ranges::count(t->content, L'\n') + !t->content.ends_with(L'\n');
        const auto columns = detectTable(doc.extension, t->content).columns;
        auto summary = std::format(L"{} {}", n, doc.language.text(n == 1 ? L"line" : L"lines"));
        if (columns)
            summary += std::format(L" | {} {}", columns, doc.language.text(columns == 1 ? L"column" : L"columns"));
        return Properties{.comment = summary + L" | " + t->encoding,
                          .lines = n, .columns = columns, .encoding = t->encoding};
    }
};
}
const IFormatHandler& codeText() { static CodeTextHandler h; return h; }
}
