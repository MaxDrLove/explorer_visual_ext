#if ENABLE_EXTRA_3D
#include "tool_gcode.h"
#include "tools.h"
#include "graphics.h"
#include <numbers>
#include <unordered_map>
#include <unordered_set>

namespace eve::tool {
namespace {
constexpr size_t headWindow = MiB, headRetry = 4 * MiB, footWindow = 256 * 1024;
constexpr size_t imageCap = 4 * MiB, maxImages = 16, maxTextLength = 120;

// Calls `f(line)` for every line; CR, LF and CRLF all end a line (some Creality images use a bare CR). `f` returns
// false to stop.
template<class F> void eachLine(Text text, F&& f) {
    size_t i = 0;
    const size_t n = text.size();
    while (i < n) {
        size_t j = i;
        while (j < n && text[j] != '\n' && text[j] != '\r') ++j;
        if (!f(text.substr(i, j - i))) return;
        i = j + 1;
        if (j + 1 < n && text[j] == '\r' && text[j + 1] == '\n') ++i;
    }
}
[[nodiscard]] bool letter(char c) noexcept { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
[[nodiscard]] bool alnum(char c) noexcept { return letter(c) || digit(c); }
[[nodiscard]] bool hexDigit(char c) noexcept { return digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
[[nodiscard]] unsigned hexValue(char c) noexcept {
    return digit(c) ? static_cast<unsigned>(c - '0') : static_cast<unsigned>((c | 0x20) - 'a' + 10);
}
[[nodiscard]] bool base64Char(char c) noexcept { return alnum(c) || c == '+' || c == '/' || c == '='; }

// A comment line without its leading ';' marks and blanks.
[[nodiscard]] Text bare(Text line) noexcept {
    line = trim(line);
    for (int i = 0; i < 3 && !line.empty() && line.front() == ';'; ++i) line.remove_prefix(1);
    return trim(line);
}
[[nodiscard]] bool isComment(Text line) noexcept {
    line = trim(line);
    return !line.empty() && line.front() == ';';
}

// ---- Numbers in G-code words: sign, digits and a fraction, no exponent (E is the extruder axis). ----
[[nodiscard]] size_t fastNumber(const char* p, const char* end, double& out) noexcept {
    static constexpr double powers[]{1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
                                     1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
    const char* s = p;
    bool negative = false;
    if (s < end && (*s == '-' || *s == '+')) {
        negative = *s == '-';
        ++s;
    }
    uint64_t mantissa = 0;
    int scale = 0;
    bool any = false;
    while (s < end && digit(*s)) {
        any = true;
        if (mantissa < 100'000'000'000'000'000ull) mantissa = mantissa * 10 + static_cast<unsigned>(*s - '0');
        else ++scale;
        ++s;
    }
    if (s < end && *s == '.') {
        ++s;
        while (s < end && digit(*s)) {
            any = true;
            if (mantissa < 100'000'000'000'000'000ull) {
                mantissa = mantissa * 10 + static_cast<unsigned>(*s - '0');
                --scale;
            }
            ++s;
        }
    }
    if (!any) return 0;
    double value = static_cast<double>(mantissa);
    if (scale > 0) value *= scale <= 22 ? powers[scale] : std::pow(10., scale);
    else if (scale < 0) value /= -scale <= 22 ? powers[-scale] : std::pow(10., -scale);
    out = negative ? -value : value;
    return static_cast<size_t>(s - p);
}

// ---- Metadata comments ----
enum class Key {
    none, time, timeAlt, filamentMm, filamentCm3, filamentG, filamentLength, filamentVolume, filamentUsed,
    layerHeight, layers, nozzle, material, printer, printerId, flavor, maxZHeight, nozzleTemp, bedTemp, bedShape,
    minX, minY, minZ, maxX, maxY, maxZ      // the six bounding box keys must stay in this order
};
[[nodiscard]] Key keyOf(Text normalized) {
    static const std::unordered_map<std::string_view, Key> keys{
        {"estimated printing time (normal mode)", Key::time}, {"estimated printing time", Key::time},
        {"total estimated time", Key::time}, {"model printing time", Key::timeAlt}, {"time", Key::time},
        {"print time", Key::time}, {"build time", Key::time},
        {"filament used [mm]", Key::filamentMm}, {"total filament length [mm]", Key::filamentMm},
        {"filament used [cm3]", Key::filamentCm3}, {"total filament volume [cm^3]", Key::filamentCm3},
        {"filament used [g]", Key::filamentG}, {"total filament used [g]", Key::filamentG},
        {"total filament weight [g]", Key::filamentG}, {"plastic weight", Key::filamentG},
        {"filament length", Key::filamentLength}, {"plastic volume", Key::filamentVolume},
        {"filament used", Key::filamentUsed},
        {"layer height", Key::layerHeight}, {"total layer number", Key::layers}, {"total layers count", Key::layers},
        {"layer count", Key::layers}, {"nozzle diameter", Key::nozzle}, {"filament type", Key::material},
        {"printer model", Key::printer}, {"printer settings id", Key::printerId},
        {"target machine.name", Key::printer}, {"flavor", Key::flavor}, {"gcode flavor", Key::flavor},
        {"max z height", Key::maxZHeight}, {"temperature", Key::nozzleTemp}, {"nozzle temperature", Key::nozzleTemp},
        {"bed temperature", Key::bedTemp}, {"bed shape", Key::bedShape}, {"printable area", Key::bedShape},
        {"minx", Key::minX}, {"miny", Key::minY}, {"minz", Key::minZ}, {"maxx", Key::maxX}, {"maxy", Key::maxY},
        {"maxz", Key::maxZ}};
    const auto it = keys.find(normalized);
    return it == keys.end() ? Key::none : it->second;
}

// Lower-case, '_' as blank, blanks collapsed; returns false for keys that cannot be ours (too long or empty).
[[nodiscard]] bool normalizeKey(Text key, char (&buffer)[48], size_t& length) noexcept {
    key = trim(key);
    if (key.empty() || key.size() > 44) return false;
    length = 0;
    bool blank = false;
    for (const char raw : key) {
        const char c = raw == '_' || raw == '\t' ? ' ' : lowerChar(raw);
        if (c == ' ') {
            blank = length != 0;
            continue;
        }
        if (blank && length < 47) buffer[length++] = ' ';
        blank = false;
        if (length < 47) buffer[length++] = c;
    }
    return length != 0;
}

[[nodiscard]] std::string clean(Text value) {
    value = trim(value);
    if (value.size() > maxTextLength) value = value.substr(0, maxTextLength);
    std::string out;
    for (const char c : value) out += static_cast<unsigned char>(c) < ' ' ? ' ' : c;
    return out;
}

// "1.76m", "1234.5mm (3.0cm3)", "5 in"; a bare number is millimetres.
[[nodiscard]] std::optional<double> millimetres(Text piece) {
    size_t used = 0;
    const auto value = prefixNumber(piece, &used);
    if (!value) return std::nullopt;
    const auto unit = lowered(trim(piece.substr(used)));
    if (unit.starts_with("mm") || unit.empty() || unit.front() == '(') return *value;
    if (unit.starts_with("cm")) return *value * 10;
    if (unit.starts_with("in")) return *value * 25.4;
    if (unit.front() == 'm') return *value * 1000;
    return *value;
}
// Sum of a comma separated list (one entry per extruder).
template<class F> [[nodiscard]] std::optional<double> total(Text value, F&& each) {
    std::optional<double> sum;
    size_t from = 0;
    for (int part = 0; part < 16 && from <= value.size(); ++part) {
        const auto comma = value.find(',', from);
        const auto piece = value.substr(from, comma == Text::npos ? Text::npos : comma - from);
        if (const auto v = each(piece)) sum = sum.value_or(0) + *v;
        if (comma == Text::npos) break;
        from = comma + 1;
    }
    return sum;
}
[[nodiscard]] std::optional<double> plain(Text piece) { return prefixNumber(piece); }

[[nodiscard]] std::optional<std::pair<double, double>> bedExtents(Text value) {
    double lowX = 1e300, lowY = 1e300, highX = -1e300, highY = -1e300;
    int points = 0;
    size_t from = 0;
    while (from < value.size() && points < 64) {
        auto comma = value.find(',', from);
        const auto piece = trim(value.substr(from, comma == Text::npos ? Text::npos : comma - from));
        const auto cross = piece.find_first_of("xX");
        if (cross != Text::npos) {
            const auto x = parseNumber(piece.substr(0, cross)), y = parseNumber(piece.substr(cross + 1));
            if (x && y) {
                lowX = std::min(lowX, *x), highX = std::max(highX, *x);
                lowY = std::min(lowY, *y), highY = std::max(highY, *y);
                ++points;
            }
        }
        if (comma == Text::npos) break;
        from = comma + 1;
    }
    if (points < 3 || highX - lowX <= 0 || highY - lowY <= 0 || highX - lowX > 1e5 || highY - lowY > 1e5) return std::nullopt;
    return std::pair{highX - lowX, highY - lowY};
}

// ---- Picture decoding helpers ----
[[nodiscard]] uint32_t be16(Bytes b, size_t i) noexcept { return octet(b, i) << 8 | octet(b, i + 1); }

[[nodiscard]] bool jpegSize(Bytes b, UINT& w, UINT& h) {
    size_t i = 2;
    for (int step = 0; step < 64 && i + 9 <= b.size(); ++step) {
        if (octet(b, i) != 0xFF) return false;
        const unsigned marker = octet(b, i + 1);
        if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
            h = be16(b, i + 5);
            w = be16(b, i + 7);
            return true;
        }
        i += 2 + be16(b, i + 2);
    }
    return false;
}

[[nodiscard]] std::optional<GcodeImage> makeImage(Buffer data, UINT width, UINT height) {
    if (data.size() < 16) return std::nullopt;
    GcodeImage image;
    const Bytes view = data;
    if (std::ranges::equal(view.first(4), std::array<std::byte, 4>{std::byte{0x89}, std::byte{'P'}, std::byte{'N'}, std::byte{'G'}})) {
        image.kind = GcodeImage::Kind::png;
        if (data.size() >= 24) {
            width = number(view, 16, 4);
            height = number(view, 20, 4);
        }
    } else if (octet(view, 0) == 0xFF && octet(view, 1) == 0xD8 && octet(view, 2) == 0xFF) {
        image.kind = GcodeImage::Kind::jpeg;
        UINT w = 0, h = 0;
        if (jpegSize(view, w, h)) width = w, height = h;
    } else if (chars(view.first(4)) == "qoif" && data.size() >= 14) {
        image.kind = GcodeImage::Kind::qoi;
        width = number(view, 4, 4);
        height = number(view, 8, 4);
    } else {
        return std::nullopt;
    }
    if (!validImage(width, height)) return std::nullopt;
    image.width = width;
    image.height = height;
    image.data = std::move(data);
    return image;
}

// ---- Header and footer scan ----
class HeadParser {
public:
    explicit HeadParser(GcodeHead& head) : head_(head), meta_(head.meta) {}

    // `partial` tells that the text ends inside the file, so an unfinished image block means "cut off".
    void feed(Text text, bool partial) {
        eachLine(text, [&](Text line) { return accept(line); });
        if (partial && (block_ || raw_)) {
            head_.cutOff = true;
            block_.reset();
            raw_.reset();
        }
        finishBlock();
        finishRaw();
    }
    void settle() {
        if (!meta_.seconds && alternative_) meta_.seconds = alternative_;
        if (!meta_.nozzleTemp && commandNozzle_) meta_.nozzleTemp = commandNozzle_;
        if (!meta_.bedTemp && commandBed_) meta_.bedTemp = commandBed_;
        if (!meta_.filamentMm && volumeFallback_.length) meta_.filamentMm = volumeFallback_.length;
        if (!meta_.filamentCm3 && volumeFallback_.volume) meta_.filamentCm3 = volumeFallback_.volume;
        if (meta_.printer.empty()) meta_.printer = printerId_;
        if (std::ranges::all_of(box_, [](const auto& v) { return v.has_value(); }) && *box_[3] >= *box_[0] &&
            *box_[4] >= *box_[1] && *box_[5] >= *box_[2]) {
            meta_.lo = Vec{*box_[0], *box_[1], *box_[2]};
            meta_.hi = Vec{*box_[3], *box_[4], *box_[5]};
        }
    }

private:
    struct Fallback {
        std::optional<double> length, volume;
    };

    bool accept(Text line) {
        if (block_) return continueBlock(line);
        if (raw_) return continueRaw(line);
        const auto t = trim(line);
        if (t.empty()) return true;
        if (t.front() == ';') {
            comment(bare(t));
            return true;
        }
        if (t.front() == '(') return true;
        command(t);
        return true;
    }

    // --- commands seen in the header: extrusion mode, units, first temperatures ---
    void command(Text t) {
        if (t.size() < 2 || !letter(t[0]) || letter(t[1])) return;
        const char c = static_cast<char>(t[0] & ~0x20);
        size_t used = 0;
        const auto code = fastNumberAt(t.substr(1), used);
        if (!code) return;
        const int n = static_cast<int>(*code);
        if (c == 'M') {
            if (n == 82) head_.relativeE = false;
            else if (n == 83) head_.relativeE = true;
            else if (n == 104 || n == 109 || n == 140 || n == 190) {
                if (const auto s = wordValue(t, 'S'); s && *s > 0 && *s < 1000) {
                    auto& slot = (n == 104 || n == 109) ? commandNozzle_ : commandBed_;
                    if (!slot || n == 109 || n == 190) slot = *s;
                }
            }
        } else if (c == 'G') {
            if (n == 20 && !unitsSeen_) head_.inches = true, unitsSeen_ = true;
            else if (n == 21) unitsSeen_ = true;
            else if (n >= 0 && n <= 3) head_.commands = true;
        }
    }
    static std::optional<double> fastNumberAt(Text s, size_t& used) {
        double value{};
        used = fastNumber(s.data(), s.data() + s.size(), value);
        if (!used) return std::nullopt;
        return value;
    }
    static std::optional<double> wordValue(Text line, char word) {
        for (size_t i = 1; i < line.size(); ++i) {
            if (line[i] == ';') break;
            if ((line[i] & ~0x20) == word && (line[i - 1] == ' ' || line[i - 1] == '\t')) {
                size_t used = 0;
                return fastNumberAt(line.substr(i + 1), used);
            }
        }
        return std::nullopt;
    }

    // --- comments ---
    void comment(Text t) {
        if (t.empty()) return;
        if (auto start = blockStart(t)) {
            block_ = std::move(start);
            return;
        }
        if (istarts(t, "simage:") || istarts(t, "gimage:")) {
            raw_.emplace();
            raw_->rows.emplace_back(rawPayload(t.substr(7)));
            return;
        }
        if (istarts(t, "thumbnail:")) return inlineImage(trim(t.substr(10)));
        if (istarts(t, "generated by ")) return setSlicer(t.substr(13));
        if (istarts(t, "generated with ")) return setSlicer(t.substr(15));
        if (istarts(t, "g-code generated by ")) return setSlicer(t.substr(20));
        if (istarts(t, "sliced by ")) return setSlicer(t.substr(10));
        if (istarts(t, "bambustudio ") || istarts(t, "orcaslicer ")) return setSlicer(t);
        size_t from = 0;
        for (int part = 0; part < 4 && from < t.size(); ++part) {
            const auto cut = t.find(';', from);
            pair(t.substr(from, cut == Text::npos ? Text::npos : cut - from));
            if (cut == Text::npos) break;
            from = cut + 1;
        }
    }
    void setSlicer(Text value) {
        if (!meta_.slicer.empty()) return;
        value = trim(value);
        if (const auto on = value.rfind(" on "); on != Text::npos && on + 4 < value.size() && digit(value[on + 4])) value = value.substr(0, on);
        std::string name = clean(value);
        if (name.starts_with("Cura_SteamEngine")) name = "Cura" + name.substr(16);
        if (const auto r = name.find("(R)"); r != std::string::npos) name.erase(r, 3);
        meta_.slicer = name;
    }

    void pair(Text segment) {
        const auto sep = segment.find_first_of("=:");
        if (sep == Text::npos) return;
        char buffer[48];
        size_t length = 0;
        if (!normalizeKey(segment.substr(0, sep), buffer, length)) return;
        const Key key = keyOf(Text(buffer, length));
        if (key == Key::none) return;
        const Text value = trim(segment.substr(sep + 1));
        if (value.empty()) return;
        store(key, value);
    }

    void store(Key key, Text value) {
        auto& m = meta_;
        auto first = [](auto& slot, std::optional<double> v) {
            if (!slot && v && std::isfinite(*v) && *v >= 0) slot = *v;
        };
        switch (key) {
        case Key::time: first(m.seconds, parseDuration(value)); break;
        case Key::timeAlt: first(alternative_, parseDuration(value)); break;
        case Key::filamentMm: first(m.filamentMm, total(value, plain)); break;
        case Key::filamentCm3: first(m.filamentCm3, total(value, plain)); break;
        case Key::filamentG: first(m.filamentGrams, total(value, plain)); break;
        case Key::filamentLength: first(volumeFallback_.length, total(value, millimetres)); break;
        case Key::filamentVolume: {
            if (const auto mm3 = plain(value); mm3 && !volumeFallback_.volume) volumeFallback_.volume = *mm3 / 1000;
            break;
        }
        case Key::filamentUsed: {
            first(volumeFallback_.length, total(value.substr(0, value.find('(')), millimetres));
            if (const auto open = value.find('('); open != Text::npos) {
                size_t used = 0;
                const auto volume = prefixNumber(value.substr(open + 1), &used);
                if (volume && !volumeFallback_.volume) volumeFallback_.volume = *volume;
            }
            break;
        }
        case Key::layerHeight: first(m.layerHeight, plain(value)); break;
        case Key::layers:
            if (const auto n = plain(value); n && !m.layers && *n >= 1 && *n < 1e7) m.layers = static_cast<uint64_t>(*n);
            break;
        case Key::nozzle: first(m.nozzle, plain(value)); break;
        case Key::material:
            if (m.material.empty()) m.material = clean(value.substr(0, value.find_first_of(";,")));
            break;
        case Key::printer:
            if (m.printer.empty()) m.printer = clean(value);
            break;
        case Key::printerId:
            if (printerId_.empty()) printerId_ = clean(value);
            break;
        case Key::flavor:
            if (m.flavor.empty()) m.flavor = clean(value);
            break;
        case Key::maxZHeight: first(m.maxZ, plain(value)); break;
        case Key::nozzleTemp: first(m.nozzleTemp, plain(value)); break;
        case Key::bedTemp: first(m.bedTemp, plain(value)); break;
        case Key::bedShape:
            if (!m.bed) m.bed = bedExtents(value);
            break;
        case Key::minX: case Key::minY: case Key::minZ: case Key::maxX: case Key::maxY: case Key::maxZ:
            if (const auto v = plain(value); v && std::abs(*v) < 1e7) {
                auto& slot = box_[static_cast<size_t>(key) - static_cast<size_t>(Key::minX)];
                if (!slot) slot = *v;
            }
            break;
        case Key::none: break;
        }
    }
    // Snapmaker: `;thumbnail: data:image/png;base64,....` on a single line.
    void inlineImage(Text value) {
        if (!istarts(value, "data:image/") || head_.images.size() >= maxImages) return;
        const auto comma = value.find(',');
        if (comma == Text::npos) return;
        addBase64(value.substr(comma + 1), 0, 0);
    }

    // --- `; thumbnail begin WxH SIZE` ... `; thumbnail end` ---
    struct Block {
        std::string word;
        UINT width{}, height{};
        std::string payload;
        bool broken = false;
    };
    static std::optional<Block> blockStart(Text s) {
        size_t i = 0;
        while (i < s.size() && (alnum(s[i]) || s[i] == '_')) ++i;
        if (i == 0 || i > 24) return std::nullopt;
        const auto word = s.substr(0, i);
        if (!(istarts(word, "thumbnail") || iequals(word, "png") || iequals(word, "jpg") || iequals(word, "jpeg") ||
              iequals(word, "qoi")))
            return std::nullopt;
        auto rest = trim(s.substr(i));
        if (!istarts(rest, "begin")) return std::nullopt;
        rest.remove_prefix(5);
        Block block;
        block.word = lowered(word);
        auto number = [&rest](UINT& out) {
            while (!rest.empty() && !digit(rest.front())) {
                if (letter(rest.front()) && rest.front() != 'x' && rest.front() != 'X') return false;
                rest.remove_prefix(1);
            }
            UINT value = 0;
            size_t digits = 0;
            while (!rest.empty() && digit(rest.front()) && digits < 6) {
                value = value * 10 + static_cast<UINT>(rest.front() - '0');
                rest.remove_prefix(1);
                ++digits;
            }
            out = value;
            return digits != 0;
        };
        if (!number(block.width) || !number(block.height)) block.width = block.height = 0;
        return block;
    }
    bool continueBlock(Text line) {
        if (trim(line).empty()) return true;
        if (!isComment(line)) {
            finishBlock();
            return accept(line);
        }
        const auto text = bare(line);
        if (istarts(text, block_->word) && istarts(trim(text.substr(block_->word.size())), "end")) {
            finishBlock();
            return true;
        }
        if (block_->payload.size() + text.size() > imageCap * 4 / 3 + 16 || !std::ranges::all_of(text, base64Char)) {
            block_->broken = true;
            return true;
        }
        block_->payload += text;
        return true;
    }
    void finishBlock() {
        if (!block_) return;
        auto block = std::move(*block_);
        block_.reset();
        if (!block.broken && head_.images.size() < maxImages) addBase64(block.payload, block.width, block.height);
    }
    void addBase64(Text payload, UINT width, UINT height) {
        auto data = base64Decode(payload, imageCap);
        if (!data) return;
        if (auto image = makeImage(std::move(*data), width, height)) head_.images.push_back(std::move(*image));
    }

    // --- `;simage:` / `;gimage:`: rows of hex RGB565 pixels, each row on an `M10086 ;` line ---
    struct Raw {
        std::vector<std::string> rows;
        size_t total = 0;
    };
    static std::string rawPayload(Text s) {
        s = trim(s);
        while (!s.empty() && s.front() == ';') s.remove_prefix(1);
        return std::string(trim(s));
    }
    bool continueRaw(Text line) {
        auto t = trim(line);
        Text row;
        if (istarts(t, "M10086")) row = trim(t.substr(6));
        else if (!t.empty() && t.front() == ';') row = bare(t);
        else {
            finishRaw();
            return accept(line);
        }
        while (!row.empty() && row.front() == ';') row.remove_prefix(1);
        row = trim(row);
        if (row.size() < 16 || raw_->total + row.size() > imageCap * 2 || !std::ranges::all_of(row, base64Char)) {
            finishRaw();
            return accept(line);
        }
        raw_->rows.emplace_back(row);
        raw_->total += row.size();
        return true;
    }
    void finishRaw() {
        if (!raw_) return;
        auto raw = std::move(*raw_);
        raw_.reset();
        if (head_.images.size() >= maxImages) return;
        std::erase_if(raw.rows, [](const std::string& r) { return r.empty(); });
        if (raw.rows.empty()) return;
        std::string all;
        for (const auto& row : raw.rows) all += row;
        if (all.starts_with("iVBOR") || all.starts_with("/9j/")) return addBase64(all, 0, 0);
        const bool hex = std::ranges::all_of(all, hexDigit);
        if (!hex) return;
        if (istarts(all, "89504e47") || istarts(all, "ffd8ff")) {
            Buffer data;
            for (size_t i = 0; i + 1 < all.size(); i += 2)
                data.push_back(static_cast<std::byte>(hexValue(all[i]) << 4 | hexValue(all[i + 1])));
            if (auto image = makeImage(std::move(data), 0, 0)) head_.images.push_back(std::move(*image));
            return;
        }
        if (all.size() % 4) return;
        const size_t pixels = all.size() / 4;
        size_t width = raw.rows.size() > 1 ? raw.rows.front().size() / 4 : 0;
        if (!width || width * (all.size() / (width * 4)) != pixels || raw.rows.front().size() % 4) {
            width = static_cast<size_t>(std::lround(std::sqrt(static_cast<double>(pixels))));
            if (!width || width * width != pixels) return;
        }
        const size_t height = pixels / width;
        if (!validImage(static_cast<UINT>(width), static_cast<UINT>(height))) return;
        GcodeImage image;
        image.kind = GcodeImage::Kind::rgb565;
        image.width = static_cast<UINT>(width);
        image.height = static_cast<UINT>(height);
        image.data.reserve(pixels * 2);
        for (size_t i = 0; i < all.size(); i += 4) {
            image.data.push_back(static_cast<std::byte>(hexValue(all[i]) << 4 | hexValue(all[i + 1])));
            image.data.push_back(static_cast<std::byte>(hexValue(all[i + 2]) << 4 | hexValue(all[i + 3])));
        }
        head_.images.push_back(std::move(image));
    }

    GcodeHead& head_;
    GcodeMeta& meta_;
    std::optional<Block> block_;
    std::optional<Raw> raw_;
    std::optional<double> alternative_, commandNozzle_, commandBed_;
    std::array<std::optional<double>, 6> box_;
    std::string printerId_;
    Fallback volumeFallback_;
    bool unitsSeen_ = false;
};

// ---- Toolpath interpreter ----
struct Words {
    double v[26]{};
    double g[4]{}, m[3]{};
    uint32_t mask = 0;
    int gn = 0, mn = 0;
    [[nodiscard]] bool has(char c) const noexcept { return mask >> (c - 'A') & 1; }
    [[nodiscard]] double operator[](char c) const noexcept { return v[c - 'A']; }
};

void parseWords(Text s, Words& w) noexcept {
    const char* p = s.data();
    const char* const end = p + s.size();
    while (p < end) {
        const char c = *p;
        if (c == ';' || c == '*') break;
        if (c == '(') {
            while (p < end && *p != ')') ++p;
            if (p < end) ++p;
            continue;
        }
        const char lower = static_cast<char>(c | 0x20);
        if (lower < 'a' || lower > 'z') {
            ++p;
            continue;
        }
        ++p;
        double value{};
        const size_t used = fastNumber(p, end, value);
        if (!used) continue;
        p += used;
        const char up = static_cast<char>(c & ~0x20);
        if (up == 'G') {
            if (w.gn < 4) w.g[w.gn++] = value;
        } else if (up == 'M') {
            if (w.mn < 3) w.m[w.mn++] = value;
        } else {
            w.v[up - 'A'] = value;
            w.mask |= 1u << (up - 'A');
        }
    }
}

// A polyline being extended one segment at a time; a new strand starts whenever the pen is lifted or jumps.
struct Pen {
    Wire* wire = nullptr;
    bool open = false;
    double lx{}, ly{}, lz{};
    void segment(double ax, double ay, double az, double bx, double by, double bz) {
        if (!open || lx != ax || ly != ay || lz != az) {
            lift();
            wire->begin(0, true);
            open = wire->add(ax, ay, az);
        }
        if (open && !wire->add(bx, by, bz)) lift();
        lx = bx, ly = by, lz = bz;
    }
    void lift() {
        if (open) wire->end();
        open = false;
    }
};

class Interpreter {
public:
    Interpreter(Wire& print, Wire& cut) : print_{&print}, cut_{&cut} {}
    double unit = 1;
    bool relativeE = false;
    std::unordered_set<int64_t> layers;
    bool sawE = false;

    // Starts a range whose lines do not continue the previous one: the position and the extruder reading are unknown
    // until the range itself shows them.
    void restart(bool exact, std::optional<double> z) {
        exact_ = exact;
        seenX_ = seenY_ = exact;
        haveE_ = exact;
        ox_ = oy_ = oz_ = 0;
        absolute_ = true;
        motion_ = -1;
        if (!exact && z) z_ = *z;
        print_.lift();
        cut_.lift();
    }
    void finish() {
        print_.lift();
        cut_.lift();
    }
    [[nodiscard]] bool full() const noexcept { return print_.wire->full; }
    [[nodiscard]] double z() const noexcept { return z_ + oz_; }

    void line(Text s) {
        s = trim(s);
        if (s.empty() || s.front() == ';') return;
        if (s.size() > 1 && letter(s[0]) && letter(s[1])) return;    // Klipper macros and other named commands
        Words w;
        parseWords(s, w);
        if (!w.mask && !w.gn && !w.mn) return;
        command(w);
    }

private:
    void command(const Words& w) {
        bool motionWord = false;
        for (int i = 0; i < w.gn; ++i) {
            const int g = static_cast<int>(w.g[i]);
            if (w.g[i] != g) continue;
            switch (g) {
            case 0: case 1: case 2: case 3: motion_ = g; motionWord = true; break;
            case 17: case 18: case 19: plane_ = g; break;
            case 20: unit = 25.4; break;
            case 21: unit = 1; break;
            case 28: x_ = y_ = z_ = 0, ox_ = oy_ = oz_ = 0; break;
            case 80: motion_ = -1; break;
            case 90: absolute_ = true; break;
            case 91: absolute_ = false; break;
            case 92: setPosition(w); break;
            default: break;
            }
        }
        for (int i = 0; i < w.mn; ++i) {
            if (w.m[i] == 82) relativeE = false;
            else if (w.m[i] == 83) relativeE = true;
        }
        constexpr uint32_t axes = 1u << ('X' - 'A') | 1u << ('Y' - 'A') | 1u << ('Z' - 'A') | 1u << ('E' - 'A');
        const bool circle = (motion_ == 2 || motion_ == 3) && (w.has('I') || w.has('J'));
        if (motion_ < 0 || !((w.mask & axes) || circle) || (w.gn > 0 && !motionWord)) return;
        move(w);
    }
    void setPosition(const Words& w) {
        const bool any = w.has('X') || w.has('Y') || w.has('Z') || w.has('E');
        if (!any) {
            ox_ += x_, oy_ += y_, oz_ += z_;
            x_ = y_ = z_ = e_ = 0;
            return;
        }
        if (w.has('X')) ox_ += x_ - w['X'] * unit, x_ = w['X'] * unit;
        if (w.has('Y')) oy_ += y_ - w['Y'] * unit, y_ = w['Y'] * unit;
        if (w.has('Z')) oz_ += z_ - w['Z'] * unit, z_ = w['Z'] * unit;
        if (w.has('E')) e_ = w['E'], haveE_ = true;
    }
    void move(const Words& w) {
        const bool relative = !absolute_;
        double nx = x_, ny = y_, nz = z_;
        if (w.has('X')) nx = relative ? x_ + w['X'] * unit : w['X'] * unit, seenX_ = true;
        if (w.has('Y')) ny = relative ? y_ + w['Y'] * unit : w['Y'] * unit, seenY_ = true;
        if (w.has('Z')) nz = relative ? z_ + w['Z'] * unit : w['Z'] * unit;
        bool extruding = false;
        if (w.has('E')) {
            if (!sawE) {
                sawE = true;
                cut_.wire->points.clear();
                cut_.wire->strands.clear();
                cut_.open = false;
            }
            const double value = w['E'];
            if (relativeE || relative) extruding = value > 1e-9;
            else {
                extruding = haveE_ && value > e_ + 1e-9;
                e_ = value;
                haveE_ = true;
            }
        }
        // An arc that ends where it starts is a full circle.
        const bool arcMove = (motion_ == 2 || motion_ == 3) && plane_ == 17 && (w.has('I') || w.has('J') || w.has('R'));
        if (nx != x_ || ny != y_ || nz != z_ || (arcMove && (w.has('I') || w.has('J')))) {
            if (arcMove) arc(w, nx, ny, nz, extruding);
            else segment(x_, y_, z_, nx, ny, nz, extruding);
        }
        x_ = nx, y_ = ny, z_ = nz;
    }
    void segment(double ax, double ay, double az, double bx, double by, double bz, bool extruding) {
        if (!(exact_ || (seenX_ && seenY_))) {
            print_.lift();
            cut_.lift();
            return;
        }
        if (extruding) {
            cut_.lift();
            print_.segment(ax + ox_, ay + oy_, az + oz_, bx + ox_, by + oy_, bz + oz_);
            noteLayer(bz + oz_);
        } else {
            print_.lift();
            if (!sawE && motion_ >= 1) cut_.segment(ax + ox_, ay + oy_, az + oz_, bx + ox_, by + oy_, bz + oz_);
            else cut_.lift();
        }
    }
    void noteLayer(double z) {
        const auto level = static_cast<int64_t>(std::llround(z * 1000));
        if (level != lastLevel_ && layers.size() < 50'000) {
            lastLevel_ = level;
            layers.insert(level);
        }
    }
    void arc(const Words& w, double nx, double ny, double nz, bool extruding) {
        const bool counterClockwise = motion_ == 3;
        const double dx = nx - x_, dy = ny - y_;
        double cx, cy;
        if (w.has('I') || w.has('J')) {
            cx = x_ + (w.has('I') ? w['I'] * unit : 0);
            cy = y_ + (w.has('J') ? w['J'] * unit : 0);
        } else {
            const double radius = w['R'] * unit, chord = std::hypot(dx, dy);
            if (chord < 1e-12) return segment(x_, y_, z_, nx, ny, nz, extruding);
            const double rise = radius * radius - chord * chord / 4;
            const double height = rise > 0 ? std::sqrt(rise) : 0;
            const double side = (counterClockwise ? 1. : -1.) * (radius >= 0 ? 1. : -1.);
            cx = x_ + dx / 2 - side * dy / chord * height;
            cy = y_ + dy / 2 + side * dx / chord * height;
        }
        const double radius = std::hypot(x_ - cx, y_ - cy);
        if (!std::isfinite(radius) || radius > 1e7 || radius < 1e-9) return segment(x_, y_, z_, nx, ny, nz, extruding);
        const double start = std::atan2(y_ - cy, x_ - cx);
        double sweep = std::atan2(ny - cy, nx - cx) - start;
        constexpr double turn = 2 * std::numbers::pi;
        if (counterClockwise) {
            while (sweep <= 1e-9) sweep += turn;
        } else {
            while (sweep >= -1e-9) sweep -= turn;
        }
        const int steps = std::clamp(static_cast<int>(std::ceil(std::abs(sweep) / (std::numbers::pi / 16))), 1, 72);
        double px = x_, py = y_, pz = z_;
        for (int k = 1; k <= steps; ++k) {
            double qx = nx, qy = ny, qz = nz;
            if (k < steps) {
                const double t = static_cast<double>(k) / steps, a = start + sweep * t;
                qx = cx + radius * std::cos(a);
                qy = cy + radius * std::sin(a);
                qz = z_ + (nz - z_) * t;
            }
            segment(px, py, pz, qx, qy, qz, extruding);
            px = qx, py = qy, pz = qz;
        }
    }

    Pen print_, cut_;
    double x_ = 0, y_ = 0, z_ = 0, e_ = 0, ox_ = 0, oy_ = 0, oz_ = 0;
    int motion_ = -1, plane_ = 17;
    bool absolute_ = true, exact_ = true, seenX_ = true, seenY_ = true, haveE_ = true;
    int64_t lastLevel_ = std::numeric_limits<int64_t>::min();
};

// First Z coordinate of a move in a chunk (or a `;Z:` hint): the height the chunk's first lines belong to.
[[nodiscard]] std::optional<double> firstZ(Text text, double unit) {
    int lines = 0;
    std::optional<double> found;
    eachLine(text, [&](Text line) {
        if (++lines > 6000) return false;
        line = trim(line);
        if (istarts(line, ";Z:")) {
            found = prefixNumber(line.substr(3));
            return !found;
        }
        if (line.size() < 3 || (line[0] | 0x20) != 'g' || (line[1] != '0' && line[1] != '1')) return true;
        for (size_t i = 2; i < line.size(); ++i) {
            if (line[i] == ';') break;
            if ((line[i] | 0x20) == 'z' && (line[i - 1] == ' ' || digit(line[i - 1]))) {
                double v{};
                if (fastNumber(line.data() + i + 1, line.data() + line.size(), v)) {
                    found = v * unit;
                    return false;
                }
            }
        }
        return true;
    });
    return found;
}

struct Range {
    uint64_t from, to;
};
[[nodiscard]] uint32_t reversed(uint32_t value, int bits) noexcept {
    uint32_t out = 0;
    for (int i = 0; i < bits; ++i) out |= ((value >> i) & 1) << (bits - 1 - i);
    return out;
}

// Interprets the lines that start inside [from, to); reads a little beyond `to` so that the last line is whole.
// `exact` ranges continue one another (the file is read in order); otherwise each range restarts with unknown state,
// using the first Z it contains, or `fallbackZ`, as its height.
bool interpret(Reader& reader, Interpreter& in, Range range, bool exact, std::optional<double> fallbackZ,
               const Deadline& deadline, uint64_t& scanned) {
    const uint64_t begin = range.from ? range.from - 1 : 0;
    const auto buffer = reader.read(begin, static_cast<size_t>(range.to - begin) + 1024);
    if (buffer.empty()) return false;
    const Text text = chars(buffer);
    size_t i = 0;
    if (range.from) {
        i = 1;
        if (text[0] != '\n' && text[0] != '\r') {
            while (i < text.size() && text[i] != '\n' && text[i] != '\r') ++i;
            ++i;
        }
    }
    if (!exact || !range.from) {
        std::optional<double> z = fallbackZ;
        if (!exact) {
            if (const auto seen = firstZ(text.substr(std::min(i, text.size())), in.unit)) z = seen;
        }
        in.restart(exact, z);
    }
    const bool toEnd = begin + text.size() >= reader.size();
    unsigned count = 0;
    bool stopped = false;
    while (i < text.size() && begin + i < range.to) {
        size_t j = i;
        while (j < text.size() && text[j] != '\n' && text[j] != '\r') ++j;
        if (j == text.size() && !toEnd) break;
        in.line(text.substr(i, j - i));
        i = j + 1;
        if ((++count & 2047) == 0 && (deadline.expired() || in.full())) {
            stopped = true;
            break;
        }
    }
    if (!exact) in.finish();
    scanned += std::min(range.to, reader.size()) - range.from;
    return !stopped;
}
}

std::optional<double> parseDuration(Text text) {
    text = trim(text);
    if (text.empty()) return std::nullopt;
    double seconds = 0;
    if (text.find(':') != Text::npos) {
        int parts = 0;
        size_t from = 0;
        while (from <= text.size()) {
            const auto colon = text.find(':', from);
            const auto value = parseNumber(text.substr(from, colon == Text::npos ? Text::npos : colon - from));
            if (!value || *value < 0) return std::nullopt;
            seconds = seconds * 60 + *value;
            ++parts;
            if (colon == Text::npos) break;
            from = colon + 1;
        }
        return parts >= 2 && parts <= 3 && seconds < 1e8 ? std::optional{seconds} : std::nullopt;
    }
    bool any = false;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && (text[i] == ' ' || text[i] == ',' || text[i] == '\t')) ++i;
        size_t used = 0;
        const auto value = prefixNumber(text.substr(i), &used);
        if (!value || *value < 0) break;
        i += used;
        while (i < text.size() && text[i] == ' ') ++i;
        const size_t word = i;
        while (i < text.size() && letter(text[i])) ++i;
        const auto unit = lowered(text.substr(word, i - word));
        double factor;
        if (unit.empty()) {
            if (any) break;
            factor = 1;
        } else if (unit == "d" || unit == "day" || unit == "days") factor = 86400;
        else if (unit == "h" || unit == "hr" || unit == "hrs" || unit == "hour" || unit == "hours") factor = 3600;
        else if (unit == "m" || unit == "min" || unit == "mins" || unit == "minute" || unit == "minutes") factor = 60;
        else if (unit == "s" || unit == "sec" || unit == "secs" || unit == "second" || unit == "seconds") factor = 1;
        else break;
        seconds += *value * factor;
        any = true;
    }
    return any && seconds < 1e8 ? std::optional{seconds} : std::nullopt;
}

std::string formatDuration(double seconds) {
    const auto total = static_cast<uint64_t>(std::llround(std::clamp(std::isfinite(seconds) ? seconds : 0., 0., 1e9)));
    const auto days = total / 86400, hours = total / 3600 % 24, minutes = total / 60 % 60, rest = total % 60;
    if (days) return std::format("{}d {}h {}m", days, hours, minutes);
    if (hours) return std::format("{}h {}m {}s", hours, minutes, rest);
    if (minutes) return std::format("{}m {}s", minutes, rest);
    return std::format("{}s", rest);
}

bool probeGcode(Bytes prefix) {
    if (prefix.empty()) return true;
    Text s = chars(prefix);
    if (s.starts_with("\xEF\xBB\xBF")) s.remove_prefix(3);
    size_t control = 0;
    for (const char raw : s) {
        const auto c = static_cast<unsigned char>(raw);
        if (c == 0) return false;
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r' && c != '\f') ++control;
    }
    if (control * 50 > s.size()) return false;
    const bool cut = s.size() >= 65536 && s.back() != '\n';
    size_t commands = 0, words = 0, other = 0, comments = 0, lines = 0;
    eachLine(s, [&](Text line) {
        if (++lines > 1200) return false;
        line = trim(line);
        if (line.empty()) return true;
        if (line.front() == ';' || line.front() == '(' || line.front() == '%') {
            ++comments;
            return true;
        }
        if ((line.front() | 0x20) == 'n') {
            size_t i = 1;
            while (i < line.size() && digit(line[i])) ++i;
            if (i > 1) line = trim(line.substr(i));
        }
        if (line.size() < 2 || !letter(line.front()) || !(digit(line[1]) || line[1] == '-' || line[1] == '.' || line[1] == '+')) {
            ++other;
            return true;
        }
        const char c = static_cast<char>(line.front() | 0x20);
        if ((c == 'g' || c == 'm' || c == 't') && digit(line[1])) ++commands;
        else ++words;
        return true;
    });
    if (cut && other) --other;
    if (commands + words > 0) return other <= commands + words;
    return other == 0 && comments > 0;
}

GcodeHead scanGcodeHead(Reader& reader) {
    const uint64_t size = reader.size();
    for (const size_t window : {headWindow, headRetry}) {
        GcodeHead head;
        HeadParser parser(head);
        const auto buffer = reader.read(0, window);
        const bool more = size > buffer.size();
        parser.feed(chars(buffer), more);
        // An image block that runs past the window is worth a second, larger read.
        if (head.cutOff && window == headWindow && more) continue;
        if (more) {
            const uint64_t from = std::max<uint64_t>(size - std::min<uint64_t>(size, footWindow), buffer.size());
            const auto tail = reader.read(from, footWindow);
            auto text = chars(tail);
            if (from > buffer.size()) {
                if (const auto newline = text.find('\n'); newline != Text::npos) text.remove_prefix(newline + 1);
            }
            parser.feed(text, false);
        }
        parser.settle();
        return head;
    }
    return {};
}

const GcodeImage* pickImage(const GcodeHead& head, UINT side) {
    const GcodeImage* best = nullptr;
    for (const auto& image : head.images) {
        const UINT extent = std::max(image.width, image.height);
        if (!best) {
            best = &image;
            continue;
        }
        const UINT have = std::max(best->width, best->height);
        if (side == 0) {
            if (extent > have) best = &image;
        } else if (have >= side) {
            if (extent >= side && extent < have) best = &image;
        } else if (extent > have) {
            best = &image;
        }
    }
    return best;
}

std::optional<Rgba> decodeQoi(Bytes data) {
    if (data.size() < 14 + 8 || chars(data.first(4)) != "qoif") return std::nullopt;
    const uint32_t width = number(data, 4, 4), height = number(data, 8, 4);
    const unsigned channels = octet(data, 12);
    if (!validImage(width, height) || (channels != 3 && channels != 4)) return std::nullopt;
    Rgba out{width, height, std::vector<uint8_t>(size_t{width} * height * 4)};
    uint8_t index[64][4]{};
    uint8_t px[4]{0, 0, 0, 255};
    const size_t end = data.size() - 8;
    size_t p = 14;
    unsigned run = 0;
    const size_t pixels = size_t{width} * height;
    for (size_t i = 0; i < pixels; ++i) {
        if (run) {
            --run;
        } else {
            if (p >= end) return std::nullopt;
            const unsigned b1 = octet(data, p++);
            if (b1 == 0xFE) {
                if (p + 3 > end) return std::nullopt;
                px[0] = static_cast<uint8_t>(octet(data, p)), px[1] = static_cast<uint8_t>(octet(data, p + 1)),
                px[2] = static_cast<uint8_t>(octet(data, p + 2));
                p += 3;
            } else if (b1 == 0xFF) {
                if (p + 4 > end) return std::nullopt;
                for (size_t k = 0; k < 4; ++k) px[k] = static_cast<uint8_t>(octet(data, p + k));
                p += 4;
            } else {
                switch (b1 & 0xC0) {
                case 0x00: std::copy_n(index[b1], 4, px); break;
                case 0x40:
                    px[0] = static_cast<uint8_t>(px[0] + ((b1 >> 4) & 3) - 2);
                    px[1] = static_cast<uint8_t>(px[1] + ((b1 >> 2) & 3) - 2);
                    px[2] = static_cast<uint8_t>(px[2] + (b1 & 3) - 2);
                    break;
                case 0x80: {
                    if (p >= end) return std::nullopt;
                    const unsigned b2 = octet(data, p++);
                    const int vg = static_cast<int>(b1 & 0x3F) - 32;
                    px[0] = static_cast<uint8_t>(px[0] + vg - 8 + static_cast<int>((b2 >> 4) & 15));
                    px[1] = static_cast<uint8_t>(px[1] + vg);
                    px[2] = static_cast<uint8_t>(px[2] + vg - 8 + static_cast<int>(b2 & 15));
                    break;
                }
                default: run = b1 & 0x3F; break;
                }
            }
            std::copy_n(px, 4, index[(px[0] * 3 + px[1] * 5 + px[2] * 7 + px[3] * 11) % 64]);
        }
        std::copy_n(px, 4, out.pixels.begin() + static_cast<std::ptrdiff_t>(i * 4));
    }
    return out;
}

namespace {
Result<wil::com_ptr<IWICBitmapSource>> fromRgba(const Rgba& image) {
    std::vector<uint8_t> bgra(image.pixels.size());
    for (size_t i = 0; i + 3 < image.pixels.size(); i += 4) {
        const unsigned a = image.pixels[i + 3];
        bgra[i] = static_cast<uint8_t>((image.pixels[i + 2] * a + 127) / 255);
        bgra[i + 1] = static_cast<uint8_t>((image.pixels[i + 1] * a + 127) / 255);
        bgra[i + 2] = static_cast<uint8_t>((image.pixels[i] * a + 127) / 255);
        bgra[i + 3] = static_cast<uint8_t>(a);
    }
    wil::com_ptr<IWICBitmap> bitmap;
    if (FAILED(imaging()->CreateBitmapFromMemory(image.width, image.height, GUID_WICPixelFormat32bppPBGRA, image.width * 4,
                                                 static_cast<UINT>(bgra.size()), bgra.data(), bitmap.put())))
        return fail("Unsupported or corrupt embedded image");
    return bitmap.query<IWICBitmapSource>();
}
}

Result<wil::com_ptr<IWICBitmapSource>> decodeGcodeImage(const GcodeImage& image) {
    try {
        switch (image.kind) {
        case GcodeImage::Kind::png:
        case GcodeImage::Kind::jpeg: return decodeImage(image.data);
        case GcodeImage::Kind::qoi: {
            const auto decoded = decodeQoi(image.data);
            if (!decoded) return fail("Unsupported or corrupt embedded image");
            return fromRgba(*decoded);
        }
        case GcodeImage::Kind::rgb565: {
            const size_t pixels = size_t{image.width} * image.height;
            if (!validImage(image.width, image.height) || image.data.size() < pixels * 2)
                return fail("Unsupported or corrupt embedded image");
            Rgba rgba{image.width, image.height, std::vector<uint8_t>(pixels * 4)};
            auto expand = [](unsigned v, unsigned max) { return static_cast<uint8_t>((v * 255 + max / 2) / max); };
            for (size_t i = 0; i < pixels; ++i) {
                const unsigned v = octet(image.data, i * 2) | octet(image.data, i * 2 + 1) << 8;
                rgba.pixels[i * 4] = expand(v >> 11 & 31, 31);
                rgba.pixels[i * 4 + 1] = expand(v >> 5 & 63, 63);
                rgba.pixels[i * 4 + 2] = expand(v & 31, 31);
                rgba.pixels[i * 4 + 3] = 255;
            }
            return fromRgba(rgba);
        }
        }
    } catch (const std::bad_alloc&) {
        return fail("Out of memory while decoding", E_OUTOFMEMORY);
    } catch (const wil::ResultException& e) {
        return fail("Unsupported or corrupt embedded image", e.GetErrorCode());
    }
    return fail("Unsupported or corrupt embedded image");
}

GcodePath scanGcodePath(Reader& reader, const GcodeHead& head, const PathLimits& limits) {
    GcodePath out;
    out.wire.maxPoints = limits.maxPoints;
    Wire cut;
    cut.maxPoints = limits.maxPoints / 2;
    Interpreter in(out.wire, cut);
    in.unit = head.inches ? 25.4 : 1;
    in.relativeE = head.relativeE;
    const uint64_t size = reader.size();
    const Deadline deadline(limits.time);
    constexpr uint64_t sequentialMax = 2 * MiB, slice = 512 * 1024, chunk = 128 * 1024;
    bool complete = true;
    if (size <= sequentialMax) {
        for (uint64_t from = 0; from < size && complete; from += slice) {
            complete = !deadline.expired() && reader.remaining() &&
                       interpret(reader, in, {from, std::min(size, from + slice)}, true, std::nullopt, deadline, out.scanned);
        }
        in.finish();
    } else {
        // Evenly spaced chunks, the first and the last ones first, then a van der Corput order so that a cut by the
        // time budget still leaves the whole height covered.
        const uint64_t chunks = (size + chunk - 1) / chunk;
        const uint64_t wanted = std::min<uint64_t>(chunks, std::max<uint64_t>(2, limits.bytes / (chunk + 1024)));
        complete = wanted == chunks;
        const auto chunkOf = [&](uint64_t j) { return (j * (chunks - 1) + (wanted - 1) / 2) / (wanted - 1); };
        std::vector<uint64_t> order{0, wanted - 1};
        int bits = 0;
        while ((uint64_t{1} << bits) < wanted) ++bits;
        for (uint32_t i = 0; i < (1u << bits); ++i) {
            const uint64_t j = reversed(i, bits);
            if (j > 0 && j < wanted - 1) order.push_back(j);
        }
        // Chunks without any Z word (a very long layer) take a height interpolated between the first and last chunk.
        std::optional<double> zFirst, zLast;
        for (const uint64_t j : order) {
            if (deadline.expired() || !reader.remaining()) {
                complete = false;
                break;
            }
            const uint64_t index = chunkOf(j);
            std::optional<double> guess;
            if (zFirst && zLast) guess = *zFirst + (*zLast - *zFirst) * static_cast<double>(j) / static_cast<double>(wanted - 1);
            const bool finished =
                interpret(reader, in, {index * chunk, std::min(size, (index + 1) * chunk)}, false, guess, deadline, out.scanned);
            if (j == 0) zFirst = in.z();
            else if (j == wanted - 1) zLast = in.z();
            if (!finished || in.full()) {
                complete = false;
                break;
            }
        }
    }
    out.partial = !complete || out.wire.full;
    out.cnc = !in.sawE && !cut.empty();
    if (out.cnc) out.wire = std::move(cut);
    else out.layers = out.partial ? 0 : in.layers.size();
    return out;
}
}
#endif
