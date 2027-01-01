#include "harness.h"
#include "card.h"

// The generic document card: a picture (or the labelled type icon) as thumbnail, a header + picture + rows as preview.
namespace {
using namespace tests;
using namespace eve;

bool same(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height && std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}
wil::com_ptr<IWICBitmapSource> picture(UINT w, UINT h, UINT rgb) { return take(decodeImage(solidPng(w, h, rgb))); }
// Opaque pixels within +-3 per channel of 0xRRGGBB (scaling and filtering may shift a value by one).
size_t countNear(const Bitmap& image, UINT rgb) {
    size_t n = 0;
    const int r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255;
    for (size_t i = 0; i < size_t(image.width) * image.height; ++i) {
        const BYTE* p = image.bits + 4 * i;
        n += p[3] == 255 && std::abs(p[2] - r) <= 3 && std::abs(p[1] - g) <= 3 && std::abs(p[0] - b) <= 3;
    }
    return n;
}
Document host() { return openEnglish(".json", bytes("{}")); }

EVE_TEST(card_thumbnail_is_the_type_icon_without_a_picture) {
    const auto icon = take(drawCard(host(), 128, false, {}));
    validate(icon, 128);
    CHECK(icon.width == 128 && icon.height == 128);
    CHECK(colors(icon) >= 3);
}
EVE_TEST(card_thumbnail_scales_the_picture_and_stamps_the_badge) {
    const auto doc = host();
    CardSpec spec{.title = L"Doc", .image = picture(200, 100, 0xff0000), .badge = false};
    const auto plain = take(drawCard(doc, 96, false, spec));
    validate(plain, 96);
    CHECK(plain.width == 96 && plain.height == 48);   // the aspect ratio is kept
    const auto centre = pixel(plain, 48, 24);
    CHECK(centre[3] == 255 && centre[2] > 240 && centre[1] < 15 && centre[0] < 15);
    spec.badge = true;
    const auto badged = take(drawCard(doc, 96, false, spec));
    CHECK(!same(plain, badged));
    CHECK(pixel(badged, 48, 24) == centre);   // the badge sits in a corner, not over the picture
}
EVE_TEST(card_preview_draws_header_picture_and_rows) {
    const auto doc = host();
    CardSpec spec{.title = L"Quarterly report", .rows = {{L"Author", L"Ada"}, {L"Pages", L"12"}, {L"Modified", L"today"}},
                  .image = picture(300, 200, 0x2266cc)};
    const auto page = take(drawCard(doc, 480, true, spec));
    validate(page, 480);
    CHECK(page.width == 480 && page.height == 480);
    CHECK(countNear(page, 0x2266cc) > 2000);   // the picture occupies a real share of the page
    CHECK(colors(page) >= 6);
    CHECK(same(page, take(drawCard(doc, 480, true, spec))));   // deterministic

    auto without = spec;
    without.rows.clear();
    CHECK(!same(page, take(drawCard(doc, 480, true, without))));
    without = spec;
    without.title.clear();   // the header falls back to the type label
    CHECK(!same(page, take(drawCard(doc, 480, true, without))));
    without = spec;
    without.image = nullptr;
    const auto textOnly = take(drawCard(doc, 480, true, without));
    CHECK(!same(page, textOnly) && countNear(textOnly, 0x2266cc) == 0);
}
EVE_TEST(card_preview_survives_extreme_input) {
    const auto doc = host();
    CardSpec heavy{.title = std::wstring(5000, L'W'), .image = picture(1, 2000, 0x808080)};
    for (int i = 0; i < 2000; ++i) heavy.rows.push_back({std::wstring(300, L'L'), std::wstring(5000, L'V')});
    CardSpec odd{.title = L"\u05e9\u05dc\u05d5\u05dd \u202e\U0001F600 \x01\x02 \u65e5\u672c\u8a9e",
                 .rows = {{L"", L""}, {L"\t", L"line\nbreak"}, {L"\u0627\u0644\u0639\u0631\u0628\u064a\u0629", L"\u202etxt.exe"}},
                 .image = picture(2000, 1, 0x101010)};
    for (const UINT side : {16u, 64u, 480u, 2048u}) {
        validate(take(drawCard(doc, side, true, heavy)), side);
        validate(take(drawCard(doc, side, true, odd)), side);
        validate(take(drawCard(doc, side, false, heavy)), side);
    }
    for (const UINT side : {1u, 2u, 7u}) {   // tiny canvases may fail, but never crash
        (void)drawCard(doc, side, true, odd);
        (void)drawCard(doc, side, false, odd);
    }
}
}
