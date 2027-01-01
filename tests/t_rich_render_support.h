#pragma once
#include "harness.h"
#include "rich_doc.h"
#include <climits>

// CHECKs that name the numbers when they fail: `actual` must be within `tolerance` of `expected`; CHECK_MSG adds a note.
#define CHECK_CLOSE(actual, expected, tolerance) \
    do { \
        const double actualValue_ = static_cast<double>(actual), expectedValue_ = static_cast<double>(expected); \
        if (std::abs(actualValue_ - expectedValue_) > static_cast<double>(tolerance)) \
            throw std::runtime_error(std::format("{}:{}: {} is {}, expected {} (+-{})", __FILE__, __LINE__, #actual, actualValue_, expectedValue_, \
                                                 static_cast<double>(tolerance))); \
    } while (false)
#define CHECK_MSG(condition, note) \
    do { \
        if (!(condition)) throw std::runtime_error(std::format("{}:{}: {} ({})", __FILE__, __LINE__, #condition, note)); \
    } while (false)

// Fixtures shared by the rich document renderer's tests (t_rich_render*.cpp): a tiny DOM builder, a Document rig with a
// chosen pane, theme and DPI, and queries on rendered pages.
namespace tests::richtest {
using eve::rich::Attribute;
using eve::rich::NodePtr;
using eve::rich::Tree;
using Attrs = std::vector<Attribute>;

[[nodiscard]] inline NodePtr txt(std::wstring text) { return eve::rich::makeText(std::move(text)); }

template<class... Kids>
[[nodiscard]] NodePtr el(std::string tag, Attrs attributes, Kids... kids) {
    auto node = eve::rich::makeElement(std::move(tag), std::move(attributes));
    (node->add(std::move(kids)), ...);
    return node;
}

// #document > html > (head > style, body > kids)
template<class... Kids>
[[nodiscard]] Tree page(std::wstring css, Kids... kids) {
    Tree tree;
    tree.root = eve::rich::makeElement("#document");
    auto head = eve::rich::makeElement("head");
    if (!css.empty()) head->add(el("style", {}, txt(std::move(css))));
    tree.root->add(el("html", {}, std::move(head), el("body", {}, std::move(kids)...)));
    return tree;
}

[[nodiscard]] inline std::wstring dataUri(const eve::Buffer& png, std::wstring_view mime = L"image/png") {
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::wstring out = L"data:" + std::wstring(mime) + L";base64,";
    for (size_t i = 0; i < png.size(); i += 3) {
        const uint32_t a = std::to_integer<uint32_t>(png[i]);
        const uint32_t b = i + 1 < png.size() ? std::to_integer<uint32_t>(png[i + 1]) : 0;
        const uint32_t c = i + 2 < png.size() ? std::to_integer<uint32_t>(png[i + 2]) : 0;
        const uint32_t v = a << 16 | b << 8 | c;
        out += static_cast<wchar_t>(alphabet[v >> 18 & 63]);
        out += static_cast<wchar_t>(alphabet[v >> 12 & 63]);
        out += i + 1 < png.size() ? static_cast<wchar_t>(alphabet[v >> 6 & 63]) : L'=';
        out += i + 2 < png.size() ? static_cast<wchar_t>(alphabet[v & 63]) : L'=';
    }
    return out;
}

// Applies a colour theme for the duration of one render and puts the default back.
struct ThemeScope {
    explicit ThemeScope(eve::Theme theme) noexcept { eve::setTheme(theme); }
    ~ThemeScope() { eve::setTheme(eve::Theme::light); }
    ThemeScope(const ThemeScope&) = delete;
    ThemeScope& operator=(const ThemeScope&) = delete;
};

// A document whose parsed tree is supplied by the test, with the pane the shell would report.
class Rig {
public:
    Rig(Tree tree, bool markdown = false, UINT width = 400, UINT height = 300, UINT dpi = 96, eve::Theme theme = eve::Theme::light)
        : doc_(openEnglish(markdown ? ".md" : ".html", bytes("x"))), theme_(theme) {
        doc_.cache = eve::rich::documentCache(std::move(tree), markdown);
        doc_.view = {width, height, dpi};
    }
    [[nodiscard]] eve::Document& document() noexcept { return doc_; }
    void pane(UINT width, UINT height, UINT dpi = 96) const { doc_.view = {width, height, dpi}; }
    void theme(eve::Theme theme) noexcept { theme_ = theme; }

    [[nodiscard]] eve::Result<eve::PreviewPage> tryPage(size_t first = 0) const {
        ThemeScope scope(theme_);
        return doc_.handler->render_preview_page(doc_, 512, first);
    }
    [[nodiscard]] eve::PreviewPage page(size_t first = 0) const { return take(tryPage(first)); }
    [[nodiscard]] eve::Bitmap thumbnail(UINT side = 128) const {
        ThemeScope scope(theme_);
        return take(doc_.handler->render_thumbnail(doc_, side));
    }
    [[nodiscard]] eve::Properties properties() const { return take(doc_.handler->read_properties(doc_)); }

private:
    eve::Document doc_;
    eve::Theme theme_;
};

// ---- Pixels ----------------------------------------------------------------------------------------------------
[[nodiscard]] inline uint32_t rgbAt(const eve::Bitmap& image, UINT x, UINT y) {
    const auto p = pixel(image, x, y);
    return uint32_t(p[2]) << 16 | uint32_t(p[1]) << 8 | p[0];
}
[[nodiscard]] inline bool within(uint32_t a, uint32_t b, int tolerance) noexcept {
    for (int shift = 0; shift < 24; shift += 8)
        if (std::abs(int(a >> shift & 255) - int(b >> shift & 255)) > tolerance) return false;
    return true;
}

struct Region {   // half-open: [left, right) x [top, bottom)
    UINT left{0}, top{0}, right{UINT_MAX}, bottom{UINT_MAX};
};
struct Box {
    int left{INT_MAX}, top{INT_MAX}, right{-1}, bottom{-1};
    size_t count{};
    [[nodiscard]] bool empty() const noexcept { return count == 0; }
    [[nodiscard]] int width() const noexcept { return empty() ? 0 : right - left + 1; }
    [[nodiscard]] int height() const noexcept { return empty() ? 0 : bottom - top + 1; }
};

template<class Match>
[[nodiscard]] Box scan(const eve::Bitmap& image, Region region, Match match) {
    Box box;
    const UINT right = std::min(region.right, image.width), bottom = std::min(region.bottom, image.height);
    for (UINT y = region.top; y < bottom; ++y)
        for (UINT x = region.left; x < right; ++x) {
            if (!match(rgbAt(image, x, y))) continue;
            box.left = std::min(box.left, int(x));
            box.top = std::min(box.top, int(y));
            box.right = std::max(box.right, int(x));
            box.bottom = std::max(box.bottom, int(y));
            ++box.count;
        }
    return box;
}
// Bounding box of the pixels within `tolerance` (per channel) of 0xRRGGBB.
[[nodiscard]] inline Box find(const eve::Bitmap& image, uint32_t rgb, int tolerance = 0, Region region = {}) {
    return scan(image, region, [&](uint32_t value) { return within(value, rgb, tolerance); });
}
// Bounding box of everything that is not `background`: the extent of the drawn text and shapes.
[[nodiscard]] inline Box ink(const eve::Bitmap& image, uint32_t background, int tolerance = 0, Region region = {}) {
    return scan(image, region, [&](uint32_t value) { return !within(value, background, tolerance); });
}

// Rows (or columns) in which a single run of colour `rgb` (within `tolerance` per channel) is at least `minRun` pixels
// long: the lines a border or a text decoration draws.
[[nodiscard]] inline std::vector<int> lineRows(const eve::Bitmap& image, uint32_t rgb, UINT minRun, Region region = {}, int tolerance = 0) {
    std::vector<int> rows;
    const UINT right = std::min(region.right, image.width), bottom = std::min(region.bottom, image.height);
    for (UINT y = region.top; y < bottom; ++y) {
        UINT run = 0, best = 0;
        for (UINT x = region.left; x < right; ++x) {
            run = within(rgbAt(image, x, y), rgb, tolerance) ? run + 1 : 0;
            best = std::max(best, run);
        }
        if (best >= minRun) rows.push_back(int(y));
    }
    return rows;
}
[[nodiscard]] inline std::vector<int> lineColumns(const eve::Bitmap& image, uint32_t rgb, UINT minRun, Region region = {}, int tolerance = 0) {
    std::vector<int> columns;
    const UINT right = std::min(region.right, image.width), bottom = std::min(region.bottom, image.height);
    for (UINT x = region.left; x < right; ++x) {
        UINT run = 0, best = 0;
        for (UINT y = region.top; y < bottom; ++y) {
            run = within(rgbAt(image, x, y), rgb, tolerance) ? run + 1 : 0;
            best = std::max(best, run);
        }
        if (best >= minRun) columns.push_back(int(x));
    }
    return columns;
}

[[nodiscard]] inline bool sameBits(const eve::Bitmap& a, const eve::Bitmap& b) {
    return a.width == b.width && a.height == b.height && std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}

// Wall-clock milliseconds taken by `body`.
template<class Body>
[[nodiscard]] long long millis(Body&& body) {
    const auto start = std::chrono::steady_clock::now();
    body();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
}

inline constexpr uint32_t kWhite = 0xFFFFFF, kDarkPage = 0x0D1117;
}
