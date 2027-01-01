#include "struct_common.h"
#include <array>
#include <cctype>
#include <numeric>

namespace eve::structured {
Result<Buffer> load(const Document& doc, uint64_t limit) {
    if (!doc.stream) return fail("Missing stream", E_POINTER);
    const uint64_t size = doc.stream->size();
    if (size > limit) return fail("Format size limit exceeded", E_INVALIDARG);
    Buffer data;
    data.reserve(static_cast<size_t>(size));
    data.assign(doc.data.begin(), doc.data.begin() + static_cast<ptrdiff_t>(std::min<uint64_t>(doc.data.size(), size)));
    constexpr size_t chunk = 8 * MiB;
    while (data.size() < size) {
        const auto want = static_cast<size_t>(std::min<uint64_t>(chunk, size - data.size()));
        auto part = doc.stream->read(data.size(), want);
        if (!part) return std::unexpected(part.error());
        if (part->empty()) return fail("Short stream read", STG_E_READFAULT);
        data.insert(data.end(), part->begin(), part->end());
    }
    return data;
}

// ---- text ----------------------------------------------------------------------------------------------------
namespace {
bool hidden(wchar_t c) noexcept {
    return c < 0x20 || (c >= 0x7f && c < 0xa0) || c == 0x00ad || c == 0x061c || (c >= 0x200b && c <= 0x200f) ||
           c == 0x2028 || c == 0x2029 || (c >= 0x202a && c <= 0x202e) || (c >= 0x2060 && c <= 0x206f) ||
           c == 0xfeff || (c >= 0xfff9 && c <= 0xfffb);
}
int hexValue(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
void appendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) {
        out += static_cast<char>(0xc0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xe0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
        out += static_cast<char>(0x80 | (cp & 0x3f));
    } else {
        out += static_cast<char>(0xf0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
        out += static_cast<char>(0x80 | (cp & 0x3f));
    }
}
}

std::wstring tidy(std::wstring_view text) {
    std::wstring out(text);
    for (auto& c : out)
        if (hidden(c)) c = c == L'\t' ? L' ' : L'?';
    return out;
}
std::wstring clip(std::wstring_view text, size_t maxChars) {
    if (text.size() <= maxChars) return std::wstring(text);
    size_t cut = maxChars ? maxChars - 1 : 0;
    // Never split a surrogate pair.
    if (cut && cut < text.size() && text[cut - 1] >= 0xd800 && text[cut - 1] < 0xdc00) --cut;
    return std::wstring(text.substr(0, cut)) + L'…';
}
std::wstring tidyUtf8(std::string_view utf8, size_t maxChars) {
    // Decode only what can be shown: a URL or a name can be megabytes long.
    utf8 = utf8.substr(0, std::min<size_t>(utf8.size(), maxChars * 4 + 16));
    return clip(tidy(widen(utf8)), maxChars);
}

std::string stripAnsi(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c != '\x1b') {
            if (c == '\b' || c == '\x07' || c == '\x0c' || c == '\x0b') continue;
            out += c;
            continue;
        }
        if (i + 1 >= text.size()) break;
        const char kind = text[i + 1];
        if (kind == '[') {
            size_t j = i + 2;
            while (j < text.size() && j < i + 72 && !(text[j] >= '@' && text[j] <= '~')) ++j;
            i = j;
        } else if (kind == ']') {
            size_t j = i + 2;
            while (j < text.size() && j < i + 2048 && text[j] != '\x07' && !(text[j] == '\x1b' && j + 1 < text.size() && text[j + 1] == '\\')) ++j;
            i = j < text.size() && text[j] == '\x1b' ? j + 1 : j;
        } else ++i;
    }
    return out;
}

std::string htmlToText(std::string_view html, size_t limit) {
    std::string out;
    out.reserve(std::min(html.size(), limit));
    const auto breakLine = [&] {
        while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
        if (!out.empty() && out.back() != '\n') out += '\n';
    };
    const auto starts = [&](size_t at, std::string_view word) {
        if (at + word.size() > html.size()) return false;
        for (size_t k = 0; k < word.size(); ++k)
            if ((html[at + k] | 0x20) != word[k]) return false;
        return true;
    };
    size_t i = 0;
    while (i < html.size() && out.size() < limit) {
        const char c = html[i];
        if (c == '<' && i + 1 < html.size() && (std::isalpha(static_cast<unsigned char>(html[i + 1])) || html[i + 1] == '/' || html[i + 1] == '!')) {
            if (html.compare(i, 4, "<!--") == 0) {
                const auto stop = html.find("-->", i + 4);
                i = stop == html.npos ? html.size() : stop + 3;
                continue;
            }
            const bool closing = html[i + 1] == '/';
            const size_t nameAt = i + (closing ? 2 : 1);
            size_t nameEnd = nameAt;
            while (nameEnd < html.size() && std::isalnum(static_cast<unsigned char>(html[nameEnd]))) ++nameEnd;
            std::string name;
            for (size_t k = nameAt; k < nameEnd && name.size() < 12; ++k) name += static_cast<char>(html[k] | 0x20);
            const auto stop = html.find('>', nameEnd);
            const size_t next = stop == html.npos ? html.size() : stop + 1;
            if (!closing && (name == "style" || name == "script")) {
                size_t k = next;
                for (; k < html.size(); ++k)
                    if (html[k] == '<' && html.compare(k, 2, "</") == 0 && starts(k + 2, name)) break;
                const auto close = html.find('>', k);
                i = close == html.npos ? html.size() : close + 1;
                continue;
            }
            if (name == "br" || name == "p" || name == "div" || name == "tr" || name == "li" || name == "ul" || name == "ol" ||
                name == "table" || name == "pre" || (name.size() == 2 && name[0] == 'h' && std::isdigit(static_cast<unsigned char>(name[1]))))
                breakLine();
            else if (closing && (name == "td" || name == "th")) out += '\t';
            i = next;
            continue;
        }
        if (c == '&') {
            const auto semi = html.find(';', i + 1);
            if (semi != html.npos && semi - i <= 10) {
                const auto entity = html.substr(i + 1, semi - i - 1);
                uint32_t cp = 0;
                bool known = true;
                if (entity == "amp") cp = '&';
                else if (entity == "lt") cp = '<';
                else if (entity == "gt") cp = '>';
                else if (entity == "quot") cp = '"';
                else if (entity == "apos") cp = '\'';
                else if (entity == "nbsp") cp = ' ';
                else if (entity.size() > 1 && entity[0] == '#') {
                    const bool hex = entity[1] == 'x' || entity[1] == 'X';
                    for (size_t k = hex ? 2 : 1; k < entity.size(); ++k) {
                        const int d = hex ? hexValue(entity[k]) : (entity[k] >= '0' && entity[k] <= '9' ? entity[k] - '0' : -1);
                        if (d < 0) {
                            known = false;
                            break;
                        }
                        cp = cp * (hex ? 16u : 10u) + static_cast<uint32_t>(d);
                        if (cp > 0x10ffff) {
                            known = false;
                            break;
                        }
                    }
                    if (known && (cp == 0 || (cp >= 0xd800 && cp < 0xe000))) cp = 0xfffd;
                } else known = false;
                if (known) {
                    appendUtf8(out, cp);
                    i = semi + 1;
                    continue;
                }
            }
        }
        // Collapse the indentation HTML sources carry, but keep line breaks that came from <pre>-like text.
        if (c == '\n' || c == '\r' || c == '\t' || c == ' ') {
            if (!out.empty() && out.back() != ' ' && out.back() != '\n' && out.back() != '\t') out += ' ';
            ++i;
            continue;
        }
        out += c;
        ++i;
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == ' ' || out.back() == '\t')) out.pop_back();
    return out;
}

std::vector<std::string_view> splitLines(std::string_view text, size_t maxLines) {
    std::vector<std::string_view> lines;
    size_t start = 0;
    while (start <= text.size() && lines.size() < maxLines) {
        auto end = text.find('\n', start);
        const bool last = end == text.npos;
        if (last) end = text.size();
        auto piece = text.substr(start, end - start);
        while (!piece.empty() && piece.back() == '\r') piece.remove_suffix(1);
        if (const auto cr = piece.rfind('\r'); cr != piece.npos) piece.remove_prefix(cr + 1);
        // A trailing newline does not start another (empty) line.
        if (!(last && piece.empty() && start > 0)) lines.push_back(piece);
        if (last) break;
        start = end + 1;
    }
    return lines;
}

std::string lowered(std::string_view text) {
    std::string out(text);
    for (auto& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return out;
}

namespace {
int64_t daysFromCivil(int64_t y, unsigned m, unsigned d) noexcept {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const auto yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}
bool number(std::string_view s, size_t& i, size_t digits, int& out) noexcept {
    if (i + digits > s.size()) return false;
    out = 0;
    for (size_t k = 0; k < digits; ++k) {
        const char c = s[i + k];
        if (c < '0' || c > '9') return false;
        out = out * 10 + (c - '0');
    }
    i += digits;
    return true;
}
}

std::optional<double> parseIso8601(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\n' || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\n' || s.back() == '\r')) s.remove_suffix(1);
    size_t i = 0;
    int year{}, month{}, day{}, hour = 0, minute = 0, second = 0;
    if (!number(s, i, 4, year) || i >= s.size() || s[i] != '-') return std::nullopt;
    ++i;
    if (!number(s, i, 2, month) || i >= s.size() || s[i] != '-') return std::nullopt;
    ++i;
    if (!number(s, i, 2, day)) return std::nullopt;
    if (year < 1 || month < 1 || month > 12 || day < 1 || day > 31) return std::nullopt;
    double fraction = 0, offset = 0;
    if (i < s.size()) {
        if (s[i] != 'T' && s[i] != 't' && s[i] != ' ') return std::nullopt;
        ++i;
        if (!number(s, i, 2, hour) || i >= s.size() || s[i] != ':') return std::nullopt;
        ++i;
        if (!number(s, i, 2, minute)) return std::nullopt;
        if (i < s.size() && s[i] == ':') {
            ++i;
            if (!number(s, i, 2, second)) return std::nullopt;
            if (i < s.size() && (s[i] == '.' || s[i] == ',')) {
                ++i;
                double scale = 0.1;
                const size_t from = i;
                while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
                    if (i - from < 9) {
                        fraction += (s[i] - '0') * scale;
                        scale /= 10;
                    }
                    ++i;
                }
                if (i == from) return std::nullopt;
            }
        }
        if (hour > 24 || minute > 59 || second > 60) return std::nullopt;
        if (i < s.size()) {
            if (s[i] == 'Z' || s[i] == 'z') ++i;
            else if (s[i] == '+' || s[i] == '-') {
                const double sign = s[i] == '-' ? -1 : 1;
                ++i;
                int zh{}, zm = 0;
                if (!number(s, i, 2, zh)) return std::nullopt;
                if (i < s.size() && s[i] == ':') ++i;
                if (i < s.size() && !number(s, i, 2, zm)) return std::nullopt;
                offset = sign * (zh * 3600.0 + zm * 60.0);
            } else return std::nullopt;
        }
        if (i != s.size()) return std::nullopt;
    }
    const auto days = daysFromCivil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
    return static_cast<double>(days) * 86400.0 + hour * 3600.0 + minute * 60.0 + second + fraction - offset;
}

// ---- numbers -------------------------------------------------------------------------------------------------
std::wstring decimal(double value, int digits, Language language) {
    auto text = std::format(L"{:.{}f}", value, digits);
    if (language.french()) std::ranges::replace(text, L'.', L',');
    return text;
}
std::wstring countText(uint64_t count, Language language) {
    auto digits = std::to_wstring(count);
    std::wstring out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i && (digits.size() - i) % 3 == 0) out += language.french() ? L'\u00a0' : L',';
        out += digits[i];
    }
    return out;
}
std::wstring countNoun(uint64_t count, Language language, std::wstring_view singular, std::wstring_view plural) {
    const bool one = language.french() ? count < 2 : count == 1;
    return std::format(L"{} {}", countText(count, language), language.text(one ? singular : plural));
}
std::wstring distanceText(double meters, Language language) {
    if (!std::isfinite(meters) || meters < 0) return L"-";
    if (meters < 1000) return decimal(meters, 1, language) + L" m";
    const double km = meters / 1000;
    return decimal(km, km < 100 ? 2 : (km < 1000 ? 1 : 0), language) + L" km";
}
std::wstring durationText(double seconds, Language language) {
    if (!std::isfinite(seconds) || seconds < 0) return L"-";
    const auto whole = static_cast<uint64_t>(seconds + 0.5);
    if (whole >= 86400) return std::format(L"{} d {} h {} min", whole / 86400, whole % 86400 / 3600, whole % 3600 / 60);
    if (whole >= 3600) return std::format(L"{} h {} min {} s", whole / 3600, whole % 3600 / 60, whole % 60);
    if (whole >= 60) return std::format(L"{} min {} s", whole / 60, whole % 60);
    return decimal(seconds, seconds < 10 ? 1 : 0, language) + L" s";
}
std::wstring millisText(double ms, Language language) {
    if (!std::isfinite(ms) || ms < 0) return L"-";
    if (ms < 1000) return decimal(ms, 0, language) + L" ms";
    const double seconds = ms / 1000;
    if (seconds < 60) return decimal(seconds, seconds < 10 ? 2 : 1, language) + L" s";
    return durationText(seconds, language);
}

// ---- drawing -------------------------------------------------------------------------------------------------
const Palette& paletteFor(bool light) {
    static const Palette dark{false, 0x151d29, 0x273956, 0x3b4d62, 0x1d2736, 0xe1e8f3, 0x90a2be, 0x4c9aff, 0x58a6ff,
                              0x2ea043, 0x2f81f7, 0xdb8a1f, 0xe05252, 0x7d8590, 0x33202a, 0x4a2029, 0x7aa2f7, 0xf0a04b};
    static const Palette bright{true, 0xf7f9fc, 0xdceaff, 0xc5d2e1, 0xeaeff6, 0x152333, 0x687888, 0x0b63ce, 0x0969da,
                                0x1a7f37, 0x0969da, 0xbf6a02, 0xcf222e, 0x6e7781, 0xfdecec, 0xfbdede, 0x303f9f, 0xd84315};
    return light ? bright : dark;
}

namespace {
const std::array<float, 0x250>& advances() {
    static const auto table = [] {
        std::array<float, 0x250> t{};
        t.fill(0.56f);
        wil::com_ptr<IDWriteFactory> factory;
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(factory.put())))) return t;
        wil::com_ptr<IDWriteFontCollection> fonts;
        UINT32 index{};
        BOOL exists{};
        if (FAILED(factory->GetSystemFontCollection(fonts.put())) || FAILED(fonts->FindFamilyName(L"Segoe UI", &index, &exists)) || !exists) return t;
        wil::com_ptr<IDWriteFontFamily> family;
        wil::com_ptr<IDWriteFont> face;
        wil::com_ptr<IDWriteFontFace> fontFace;
        if (FAILED(fonts->GetFontFamily(index, family.put())) ||
            FAILED(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, face.put())) ||
            FAILED(face->CreateFontFace(fontFace.put())))
            return t;
        DWRITE_FONT_METRICS metrics{};
        fontFace->GetMetrics(&metrics);
        std::array<UINT32, 0x250> codes{};
        std::iota(codes.begin(), codes.end(), 0u);
        std::array<UINT16, 0x250> glyphs{};
        std::array<DWRITE_GLYPH_METRICS, 0x250> sizes{};
        if (!metrics.designUnitsPerEm || FAILED(fontFace->GetGlyphIndices(codes.data(), static_cast<UINT32>(codes.size()), glyphs.data())) ||
            FAILED(fontFace->GetDesignGlyphMetrics(glyphs.data(), static_cast<UINT32>(codes.size()), sizes.data(), FALSE)))
            return t;
        for (size_t i = 0x20; i < t.size(); ++i)
            if (glyphs[i]) t[i] = static_cast<float>(sizes[i].advanceWidth) / static_cast<float>(metrics.designUnitsPerEm);
        return t;
    }();
    return table;
}
float advance(wchar_t c) {
    if (c < 0x250) return c < 0x20 ? 0.f : advances()[c];
    if ((c >= 0x2e80 && c < 0xa000) || (c >= 0xac00 && c < 0xd7b0) || (c >= 0xf900 && c < 0xfb00) || (c >= 0xff00 && c < 0xfff0)) return 1.f;
    if (c >= 0xd800 && c < 0xe000) return .5f;
    if (c >= 0x300 && c < 0x370) return 0.f;
    return .6f;
}
}

float Painter::proportional(std::wstring_view s, float size, bool boldFace) {
    float total = 0;
    for (const auto c : s) total += advance(c);
    return total * size * (boldFace ? 1.06f : 1.f);
}

Painter::Painter(Canvas& c, float size, bool light, Language language)
    : canvas(c), mono(c, size, light, language), pal(paletteFor(light)), font(size), locale_(language.locale()) {
    THROW_IF_FAILED(mono.factory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                                   DWRITE_FONT_STRETCH_NORMAL, size, locale_.c_str(), ui_.put()));
    THROW_IF_FAILED(ui_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
    THROW_IF_FAILED(mono.factory->CreateEllipsisTrimmingSign(ui_.get(), uiEllipsis_.put()));
}

ID2D1SolidColorBrush* Painter::brush(UINT rgb, float alpha) {
    const UINT key = (rgb & 0xffffff) | (static_cast<UINT>(std::clamp(alpha, 0.f, 1.f) * 255.f + .5f) << 24);
    auto& slot = brushes_[key];
    if (!slot) THROW_IF_FAILED(canvas.target->CreateSolidColorBrush(D2D1::ColorF(rgb, alpha), slot.put()));
    return slot.get();
}
void Painter::fill(float l, float t, float r, float b, UINT rgb, float alpha) {
    if (r > l && b > t) canvas.target->FillRectangle(D2D1::RectF(l, t, r, b), brush(rgb, alpha));
}
void Painter::frame(float l, float t, float r, float b, UINT rgb, float width, float alpha) {
    canvas.target->DrawRectangle(D2D1::RectF(l, t, r, b), brush(rgb, alpha), width);
}
void Painter::rounded(float l, float t, float r, float b, float radius, UINT rgb, float alpha) {
    if (r > l && b > t) canvas.target->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(l, t, r, b), radius, radius), brush(rgb, alpha));
}
void Painter::line(float x0, float y0, float x1, float y1, UINT rgb, float width, float alpha) {
    canvas.target->DrawLine({x0, y0}, {x1, y1}, brush(rgb, alpha), width);
}
void Painter::clipTo(float l, float t, float r, float b) {
    canvas.target->PushAxisAlignedClip(D2D1::RectF(l, t, std::max(l, r), std::max(t, b)), D2D1_ANTIALIAS_MODE_ALIASED);
}
void Painter::unclip() { canvas.target->PopAxisAlignedClip(); }

void Painter::text(std::wstring_view s, float x, float y, float w, float h, UINT rgb, Align align, float size, bool boldFace,
                   bool trim, std::span<const Run> runs) {
    if (s.empty() || w <= 0 || h <= 0) return;
    s = s.substr(0, 600);
    wil::com_ptr<IDWriteTextLayout> layout;
    THROW_IF_FAILED(mono.factory->CreateTextLayout(s.data(), static_cast<UINT32>(s.size()), ui_.get(), w, h, layout.put()));
    const DWRITE_TEXT_RANGE all{0, static_cast<UINT32>(s.size())};
    if (size > 0) THROW_IF_FAILED(layout->SetFontSize(size, all));
    if (boldFace) THROW_IF_FAILED(layout->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, all));
    if (align != Align::left)
        THROW_IF_FAILED(layout->SetTextAlignment(align == Align::right ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_CENTER));
    if (trim) {
        const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        THROW_IF_FAILED(layout->SetTrimming(&trimming, uiEllipsis_.get()));
    }
    for (const auto& run : runs) {
        if (run.start >= s.size() || !run.length) continue;
        const DWRITE_TEXT_RANGE range{run.start, static_cast<UINT32>(std::min<size_t>(run.length, s.size() - run.start))};
        if (run.style & bold) THROW_IF_FAILED(layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, range));
        if (run.style & italic) THROW_IF_FAILED(layout->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, range));
        if (run.style & code) {
            THROW_IF_FAILED(layout->SetFontFamilyName(L"Consolas", range));
            THROW_IF_FAILED(layout->SetDrawingEffect(brush(pal.light ? 0xa31515 : 0xce9178), range));
        }
        if (run.style & link) {
            THROW_IF_FAILED(layout->SetUnderline(TRUE, range));
            THROW_IF_FAILED(layout->SetDrawingEffect(brush(pal.link), range));
        }
        if (run.style & strike) THROW_IF_FAILED(layout->SetStrikethrough(TRUE, range));
    }
    canvas.target->DrawTextLayout({x, y}, layout.get(), brush(rgb), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void Painter::fixed(std::wstring_view s, float x, float y, float w, float h, UINT rgb, float size,
                    std::span<const syntax::Span> spans, bool trim) {
    if (s.empty() || w <= 0 || h <= 0) return;
    s = s.substr(0, 400);
    wil::com_ptr<IDWriteTextLayout> layout;
    THROW_IF_FAILED(mono.factory->CreateTextLayout(s.data(), static_cast<UINT32>(s.size()), mono.format.get(), w, h, layout.put()));
    if (size > 0) THROW_IF_FAILED(layout->SetFontSize(size, {0, static_cast<UINT32>(s.size())}));
    if (trim) {
        const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        THROW_IF_FAILED(layout->SetTrimming(&trimming, mono.ellipsis.get()));
    }
    for (const auto& span : spans) {
        if (span.start >= s.size() || span.kind == syntax::Kind::plain) continue;
        const auto length = std::min<size_t>(span.length, s.size() - span.start);
        THROW_IF_FAILED(layout->SetDrawingEffect(mono.inks[Typesetter::ink(span.kind)].get(), {span.start, static_cast<UINT32>(length)}));
    }
    canvas.target->DrawTextLayout({x, y}, layout.get(), brush(rgb), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

float Painter::chip(std::wstring_view s, float x, float y, float h, UINT background, UINT foreground, float size) {
    const float sz = size > 0 ? size : font * .82f;
    const float w = proportional(s, sz, true) + sz * 1.2f;
    rounded(x, y, x + w, y + h, h * .28f, background);
    text(s, x, y + (h - sz * 1.36f) / 2, w, sz * 1.5f, foreground, Align::center, sz, true, false);
    return w;
}

std::vector<std::pair<size_t, size_t>> wrapProportional(std::wstring_view text, float width, float size, bool boldFace, size_t maxLines) {
    std::vector<std::pair<size_t, size_t>> lines;
    if (text.empty()) return {{0, 0}};
    const float scale = size * (boldFace ? 1.06f : 1.f);
    size_t start = 0, i = 0, breakAt = std::wstring_view::npos;
    float x = 0;
    const auto trimmed = [&](size_t from, size_t to) {
        while (to > from && text[to - 1] == L' ') --to;
        return to;
    };
    while (i < text.size()) {
        const float w = advance(text[i]) * scale;
        if (x + w > width && i > start) {
            if (lines.size() + 1 >= maxLines) break;
            const size_t end = breakAt != std::wstring_view::npos && breakAt > start ? breakAt : i;
            lines.emplace_back(start, trimmed(start, end));
            start = end;
            while (start < text.size() && text[start] == L' ') ++start;
            i = start;
            x = 0;
            breakAt = std::wstring_view::npos;
            continue;
        }
        x += w;
        ++i;
        if (text[i - 1] == L' ' || text[i - 1] == L'-' || text[i - 1] == L'/') breakAt = i;
    }
    if (start < text.size() || lines.empty())
        lines.emplace_back(start, lines.size() + 1 >= maxLines ? text.size() : trimmed(start, text.size()));
    return lines;
}

std::vector<std::pair<size_t, size_t>> wrapFixed(std::wstring_view text, size_t columns, size_t maxLines) {
    std::vector<std::pair<size_t, size_t>> lines;
    columns = std::max<size_t>(columns, 1);
    size_t start = 0;
    while (text.size() - start > columns && lines.size() + 1 < maxLines) {
        size_t end = start + columns;
        // Keep surrogate pairs together.
        if (end < text.size() && text[end] >= 0xdc00 && text[end] < 0xe000) --end;
        lines.emplace_back(start, end);
        start = end;
    }
    lines.emplace_back(start, text.size());
    return lines;
}

Bitmap scaleTo(IWICBitmapSource* source, UINT width, UINT height) {
    UINT w{}, h{};
    THROW_IF_FAILED(source->GetSize(&w, &h));
    THROW_HR_IF(E_INVALIDARG, !validImage(w, h) || !validImage(width, height));
    auto wic = imaging();
    wil::com_ptr<IWICBitmapScaler> scaler;
    if (w != width || h != height) {
        THROW_IF_FAILED(wic->CreateBitmapScaler(scaler.put()));
        THROW_IF_FAILED(scaler->Initialize(source, width, height,
                                           uint64_t(width) * height < uint64_t(w) * h ? WICBitmapInterpolationModeFant
                                                                                       : WICBitmapInterpolationModeHighQualityCubic));
        source = scaler.get();
    }
    wil::com_ptr<IWICFormatConverter> converter;
    THROW_IF_FAILED(wic->CreateFormatConverter(converter.put()));
    THROW_IF_FAILED(converter->Initialize(source, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                          WICBitmapPaletteTypeCustom));
    auto out = dib(width, height);
    THROW_IF_FAILED(converter->CopyPixels(nullptr, width * 4, width * height * 4, out.bits));
    return out;
}

std::pair<UINT, UINT> peekImageSize(Bytes b) {
    const auto at = [&](size_t i) -> unsigned { return i < b.size() ? octet(b, i) : 0u; };
    if (b.size() >= 24 && at(0) == 0x89 && at(1) == 'P' && at(2) == 'N' && at(3) == 'G' && at(12) == 'I' && at(13) == 'H') {
        return {(at(16) << 24) | (at(17) << 16) | (at(18) << 8) | at(19), (at(20) << 24) | (at(21) << 16) | (at(22) << 8) | at(23)};
    }
    if (b.size() >= 10 && at(0) == 'G' && at(1) == 'I' && at(2) == 'F') return {at(6) | (at(7) << 8), at(8) | (at(9) << 8)};
    if (b.size() >= 4 && at(0) == 0xff && at(1) == 0xd8) {
        size_t i = 2;
        while (i + 4 <= b.size()) {
            if (at(i) != 0xff) {
                ++i;
                continue;
            }
            const unsigned marker = at(i + 1);
            if (marker == 0xff) {
                ++i;
                continue;
            }
            if (marker == 0xd8 || marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) {
                i += 2;
                continue;
            }
            const size_t length = (at(i + 2) << 8) | at(i + 3);
            if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc) {
                if (i + 9 > b.size()) return {0, 0};
                return {(at(i + 7) << 8) | at(i + 8), (at(i + 5) << 8) | at(i + 6)};
            }
            if (length < 2) return {0, 0};
            i += 2 + length;
        }
    }
    return {0, 0};
}

UINT blend(UINT from, UINT to, double t) {
    t = std::clamp(t, 0., 1.);
    UINT out = 0;
    for (int shift = 16; shift >= 0; shift -= 8) {
        const double a = (from >> shift) & 0xff, b = (to >> shift) & 0xff;
        out |= static_cast<UINT>(std::lround(a + (b - a) * t)) << shift;
    }
    return out;
}
UINT ramp(double t) {
    static constexpr UINT stops[]{0x3b5bdb, 0x1fb5c9, 0x5bc236, 0xf2b01e, 0xe8452c};
    t = std::clamp(std::isfinite(t) ? t : 0., 0., 1.) * 4;
    const auto i = std::min<size_t>(static_cast<size_t>(t), 3);
    return blend(stops[i], stops[i + 1], t - static_cast<double>(i));
}
}
