#include "asset_palette.h"
#include "archive_tree.h"
#include "asset_text.h"
#include <bit>
#include <cmath>

namespace eve::asset {
namespace {
constexpr size_t nameLimit = 120, maxNameUnits = 512, maxAseBlocks = 1000000, maxColumnsHint = 256;
constexpr uint32_t fourcc(char a, char b, char c, char d) noexcept {
    return (uint32_t(uint8_t(a)) << 24) | (uint32_t(uint8_t(b)) << 16) | (uint32_t(uint8_t(c)) << 8) | uint8_t(d);
}

double unit(double v) noexcept { return v >= 1 ? 1 : v > 0 ? v : 0; }   // also maps NaN to 0
uint32_t pack(double r, double g, double b) noexcept {
    const auto channel = [](double v) { return static_cast<uint32_t>(std::lround(unit(v) * 255)); };
    return (channel(r) << 16) | (channel(g) << 8) | channel(b);
}
double compand(double v) noexcept {
    v = unit(v);
    return v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
}
double labInverse(double t) noexcept { return t * t * t > 0.008856 ? t * t * t : (t - 16.0 / 116) / 7.787; }

// Big-endian reader that never reads past its data: a short read yields 0 and clears ok().
class Reader {
    Bytes data_;
    size_t at_ = 0;
    bool ok_ = true;
public:
    explicit Reader(Bytes data) noexcept : data_(data) {}
    [[nodiscard]] bool ok() const noexcept { return ok_; }
    [[nodiscard]] size_t left() const noexcept { return data_.size() - at_; }
    uint32_t value(size_t count) noexcept {
        if (left() < count) {
            ok_ = false;
            at_ = data_.size();
            return 0;
        }
        uint32_t v = 0;
        for (size_t i = 0; i < count; ++i) v = (v << 8) | std::to_integer<uint32_t>(data_[at_ + i]);
        at_ += count;
        return v;
    }
    uint32_t u16() noexcept { return value(2); }
    uint32_t u32() noexcept { return value(4); }
    double f32() noexcept {
        const float v = std::bit_cast<float>(value(4));
        return std::isfinite(v) ? v : 0.0;
    }
    Bytes take(size_t count) noexcept {
        if (left() < count) {
            ok_ = false;
            count = left();
        }
        const auto part = data_.subspan(at_, count);
        at_ += count;
        return part;
    }
};

// UTF-16BE text of `units` code units; trailing NULs are dropped.
std::wstring utf16be(Bytes raw, size_t units) {
    std::wstring text;
    units = std::min(units, raw.size() / 2);
    text.reserve(std::min(units, maxNameUnits));
    for (size_t i = 0; i < units && i < maxNameUnits; ++i)
        text += static_cast<wchar_t>((std::to_integer<unsigned>(raw[2 * i]) << 8) | std::to_integer<unsigned>(raw[2 * i + 1]));
    while (!text.empty() && text.back() == L'\0') text.pop_back();
    return clean(text, nameLimit);
}

bool add(Palette& palette, Swatch&& swatch) {
    if (palette.swatches.size() >= maxSwatches) {
        palette.truncated = true;
        return false;
    }
    palette.models |= 1u << static_cast<unsigned>(swatch.model);
    palette.swatches.push_back(std::move(swatch));
    return true;
}
Swatch solid(uint32_t rgb, Model model) {
    Swatch s;
    s.rgb = rgb;
    s.model = model;
    return s;
}
Swatch named(Model model) {
    Swatch s;
    s.model = model;
    s.resolved = false;
    return s;
}

// ---- GIMP palette ---------------------------------------------------------------------------------------------
bool blank(char c) noexcept { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; }
std::string_view trimmed(std::string_view s) noexcept {
    while (!s.empty() && blank(s.front())) s.remove_prefix(1);
    while (!s.empty() && blank(s.back())) s.remove_suffix(1);
    return s;
}
bool startsWith(std::string_view text, std::string_view prefix) noexcept {
    if (text.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
        if (lower(text[i]) != lower(prefix[i])) return false;
    }
    return true;
}
std::string_view withoutBom(std::string_view text) noexcept {
    return text.starts_with("\xef\xbb\xbf") ? text.substr(3) : text;
}
// Reads the decimal integer at the front of `s` (blanks skipped); it must end at a blank or at the end of the text.
bool integer(std::string_view& s, unsigned& out) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    size_t n = 0;
    unsigned v = 0;
    for (; n < s.size() && s[n] >= '0' && s[n] <= '9'; ++n) v = std::min(v * 10 + static_cast<unsigned>(s[n] - '0'), 100000u);
    if (!n || (n < s.size() && !blank(s[n]))) return false;
    s.remove_prefix(n);
    out = v;
    return true;
}

bool gimpHeader(std::string_view text) noexcept {
    text = withoutBom(text);
    while (!text.empty() && blank(text.front())) text.remove_prefix(1);
    return startsWith(text, "GIMP Palette");
}

Result<Palette> parseGimp(std::string_view text) {
    if (!gimpHeader(text)) return fail("Not a GIMP palette");
    text = withoutBom(text);
    Palette palette;
    palette.format = Format::gpl;
    palette.swatches.reserve(std::min(maxSwatches, text.size() / 6 + 1));   // a colour line takes at least 6 bytes
    bool header = false;
    for (size_t at = 0; at < text.size();) {
        const auto end = text.find_first_of("\r\n", at);
        auto line = trimmed(text.substr(at, end == std::string_view::npos ? std::string_view::npos : end - at));
        at = end == std::string_view::npos ? text.size() : end + 1;
        if (line.empty()) continue;
        if (!header) {
            header = true;   // the signature line, already validated
            continue;
        }
        if (line.front() == '#') continue;
        if (startsWith(line, "Name:")) {
            palette.name = clean(archive::decodeName(trimmed(line.substr(5)), 1252), nameLimit);
            continue;
        }
        if (startsWith(line, "Columns:")) {
            auto value = line.substr(8);
            unsigned columns = 0;
            if (integer(value, columns) && columns <= maxColumnsHint) palette.columns = columns;
            continue;
        }
        unsigned channel[3]{};
        auto rest = line;
        if (!integer(rest, channel[0]) || !integer(rest, channel[1]) || !integer(rest, channel[2])) continue;
        auto swatch = solid((std::min(channel[0], 255u) << 16) | (std::min(channel[1], 255u) << 8) | std::min(channel[2], 255u),
                            Model::rgb);
        swatch.name = clean(archive::decodeName(trimmed(rest), 1252), nameLimit);
        if (!add(palette, std::move(swatch))) break;
    }
    return palette;
}

// ---- Photoshop swatches (.aco) ----------------------------------------------------------------------------------
Swatch acoColour(uint32_t space, uint32_t w, uint32_t x, uint32_t y, uint32_t z) {
    constexpr double full = 65535, percent = 10000;
    switch (space) {
    case 0: return solid(pack(w / full, x / full, y / full), Model::rgb);
    case 1: return solid(rgbFromHsb(w * 360.0 / full, x / full, y / full), Model::hsb);
    case 2: return solid(rgbFromCmyk(1 - w / full, 1 - x / full, 1 - y / full, 1 - z / full), Model::cmyk);
    case 7: return solid(rgbFromLab(w / 100.0, static_cast<int16_t>(x) / 100.0, static_cast<int16_t>(y) / 100.0), Model::lab);
    case 8: return solid(pack(w / percent, w / percent, w / percent), Model::gray);
    case 9: return solid(rgbFromCmyk(w / percent, x / percent, y / percent, z / percent), Model::cmyk);
    default: return named(Model::book);
    }
}

struct Section {
    std::vector<Swatch> swatches;
    size_t declared{};
    bool complete{};
};
// One ACO list after its version word: a count, then 10-byte colours, each followed by a name in version 2.
Section acoSection(Reader& r, bool withNames) {
    Section section;
    section.declared = r.u16();
    section.swatches.reserve(std::min<size_t>(section.declared, r.left() / (withNames ? 14 : 10)));
    for (size_t i = 0; i < section.declared; ++i) {
        if (r.left() < (withNames ? 14u : 10u)) return section;
        const auto space = r.u16(), w = r.u16(), x = r.u16(), y = r.u16(), z = r.u16();
        auto swatch = acoColour(space, w, x, y, z);
        if (withNames) {
            const size_t units = r.u32();
            if (units > r.left() / 2) return section;
            swatch.name = utf16be(r.take(units * 2), units);
        }
        section.swatches.push_back(std::move(swatch));
    }
    section.complete = true;
    return section;
}

Result<Palette> parseAco(Bytes data) {
    Reader r(data);
    const auto version = r.u16();
    if (!r.ok() || (version != 1 && version != 2)) return fail("Not a Photoshop swatch file");
    auto section = acoSection(r, version == 2);
    // Photoshop writes the unnamed list (version 1) and then the same colours again with names (version 2).
    if (version == 1 && section.complete && r.left() >= 4 && r.u16() == 2) {
        auto named = acoSection(r, true);
        if (named.swatches.size() >= section.swatches.size()) section = std::move(named);
    }
    if (section.swatches.empty() && section.declared) return fail("The swatch list is truncated");
    Palette palette;
    palette.format = Format::aco;
    palette.swatches.reserve(section.swatches.size());
    for (auto& swatch : section.swatches)
        if (!add(palette, std::move(swatch))) break;
    return palette;
}

// ---- Adobe Swatch Exchange (.ase) -------------------------------------------------------------------------------
std::wstring aseName(Reader& body) {
    const size_t units = body.u16();
    if (!body.ok() || units > body.left() / 2) return {};
    return utf16be(body.take(units * 2), units);
}

Result<Palette> parseAse(Bytes data) {
    Reader r(data);
    if (r.u32() != fourcc('A', 'S', 'E', 'F')) return fail("Not an Adobe Swatch Exchange file");
    r.u16();
    r.u16();
    const size_t declared = r.u32();
    if (!r.ok()) return fail("The swatch file is truncated");
    Palette palette;
    palette.format = Format::ase;
    palette.swatches.reserve(std::min({declared, data.size() / 6, maxSwatches}));   // every block takes at least 6 bytes
    std::vector<std::pair<uint32_t, std::wstring>> open;   // (group number, full title) of the nested groups
    for (size_t seen = 0; seen < std::min(declared, maxAseBlocks) && r.left() >= 6; ++seen) {
        const auto type = r.u16();
        const size_t length = r.u32();
        if (length > r.left()) break;
        Reader body(r.take(length));
        if (type == 0xc001) {
            auto title = aseName(body);
            if (open.size() >= maxGroupDepth || palette.groups.size() >= maxPaletteGroups) {
                palette.truncated = true;
                break;
            }
            if (!open.empty() && !open.back().second.empty())
                title = clean(open.back().second + L" / " + title, nameLimit);
            palette.groups.push_back(title);
            open.emplace_back(static_cast<uint32_t>(palette.groups.size()), std::move(title));
        } else if (type == 0xc002) {
            if (!open.empty()) open.pop_back();
        } else if (type == 0x0001) {
            auto title = aseName(body);
            const auto model = body.u32();
            Swatch swatch;
            if (model == fourcc('R', 'G', 'B', ' ')) {
                const double red = body.f32(), green = body.f32(), blue = body.f32();
                swatch = solid(pack(red, green, blue), Model::rgb);
            } else if (model == fourcc('C', 'M', 'Y', 'K')) {
                const double c = body.f32(), m = body.f32(), y = body.f32(), k = body.f32();
                swatch = solid(rgbFromCmyk(c, m, y, k), Model::cmyk);
            } else if (model == fourcc('L', 'A', 'B', ' ')) {
                const double l = body.f32(), a = body.f32(), b = body.f32();
                swatch = solid(rgbFromLab(l * 100, a, b), Model::lab);
            } else if (model == fourcc('G', 'r', 'a', 'y')) {
                const double gray = body.f32();
                swatch = solid(pack(gray, gray, gray), Model::gray);
            } else {
                swatch = named(Model::book);
            }
            if (!body.ok()) continue;
            swatch.name = std::move(title);
            swatch.group = open.empty() ? 0 : open.back().first;
            if (!add(palette, std::move(swatch))) break;
        }
    }
    if (palette.groups.size() == 1) palette.name = palette.groups.front();
    return palette;
}

uint32_t word(Bytes data, size_t at) noexcept {
    return at + 2 <= data.size() ? (std::to_integer<uint32_t>(data[at]) << 8) | std::to_integer<uint32_t>(data[at + 1]) : 0;
}
}

uint32_t rgbFromCmyk(double c, double m, double y, double k) noexcept {
    const double ink = 1 - unit(k);
    return pack((1 - unit(c)) * ink, (1 - unit(m)) * ink, (1 - unit(y)) * ink);
}
uint32_t rgbFromHsb(double hue, double saturation, double brightness) noexcept {
    const double s = unit(saturation), v = unit(brightness);
    if (!std::isfinite(hue)) hue = 0;
    hue = std::fmod(hue, 360.0);
    if (hue < 0) hue += 360;
    const double sector = hue / 60, chroma = v * s, x = chroma * (1 - std::fabs(std::fmod(sector, 2.0) - 1)), base = v - chroma;
    double r = 0, g = 0, b = 0;
    switch (static_cast<int>(sector)) {
    case 0: r = chroma; g = x; break;
    case 1: r = x; g = chroma; break;
    case 2: g = chroma; b = x; break;
    case 3: g = x; b = chroma; break;
    case 4: r = x; b = chroma; break;
    default: r = chroma; b = x; break;
    }
    return pack(r + base, g + base, b + base);
}
uint32_t rgbFromLab(double l, double a, double b) noexcept {
    if (!std::isfinite(l) || !std::isfinite(a) || !std::isfinite(b)) return 0;
    l = std::clamp(l, 0.0, 100.0);
    const double fy = (l + 16) / 116, fx = fy + a / 500, fz = fy - b / 200;
    // D50 reference white, then the Bradford-adapted XYZ(D50) -> linear sRGB matrix.
    const double X = 0.9642 * labInverse(fx), Y = labInverse(fy), Z = 0.8249 * labInverse(fz);
    return pack(compand(3.1338561 * X - 1.6168667 * Y - 0.4906146 * Z), compand(-0.9787684 * X + 1.9161415 * Y + 0.0334540 * Z),
                compand(0.0719453 * X - 0.2289914 * Y + 1.4052427 * Z));
}

bool looksLikePalette(std::string_view ext, Bytes data) noexcept {
    if (ext == ".gpl") return gimpHeader(chars(data));
    if (ext == ".ase") return data.size() >= 12 && chars(data).starts_with("ASEF");
    if (ext != ".aco" || data.size() < 4) return false;
    const auto version = word(data, 0);
    if (version != 1 && version != 2) return false;
    // A non-empty list starts with a colour space id (0..15 are defined).
    return word(data, 2) == 0 || (data.size() >= 14 && word(data, 4) <= 15);
}

Result<Palette> parsePalette(std::string_view ext, Bytes data) try {
    if (ext == ".gpl") return parseGimp(chars(data));
    if (ext == ".aco") return parseAco(data);
    if (ext == ".ase") return parseAse(data);
    return fail("Not a palette file");
} catch (const std::bad_alloc&) {
    return fail("Out of memory while reading the palette", E_OUTOFMEMORY);
}
}
