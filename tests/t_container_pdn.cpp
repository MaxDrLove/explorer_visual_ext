#include "t_container_paint.h"

// Paint.NET: the thumbnail and the facts in the XML header, and headers that lie.
namespace {
using namespace tests;
using namespace tests::container;
using namespace eve;

constexpr uint64_t MiBytes = 1024 * 1024;
constexpr std::string_view corrupt = "Corrupt Paint.NET file";

Document pdn(const Buffer& file) { return openEnglish(".pdn", file); }
Properties propertiesOf(const Document& doc) { return take(doc.handler->read_properties(doc)); }
// The failure of a file that opens (its magic is right) but cannot be read; empty when it reads fine.
std::string failureOf(const Buffer& file) {
    const auto doc = pdn(file);
    const auto result = doc.handler->read_properties(doc);
    return result ? std::string() : result.error().message;
}
Buffer header(uint32_t length, std::string_view body) {
    Buffer out = buffer("PDN3");
    appendInt(out, length, 3);
    append(out, body);
    return out;
}
std::string thumbElement(Bytes png) { return std::format(R"(<custom><thumb png="{}" /></custom>)", base64(png)); }
}

EVE_TEST(container_pdn_reads_the_facts_and_the_thumbnail) {
    if (!handled(".pdn")) return;
    const auto doc = pdn(pdnFile(64, 48, 3, "4.3.0", solidPng(40, 30, 0x2080c0)));
    const auto p = propertiesOf(doc);
    CHECK(detail(p, L"Image size") == L"64 x 48");
    CHECK(detail(p, L"Layers") == L"3");
    CHECK(detail(p, L"Saved with") == L"Paint.NET 4.3.0");
    CHECK(detail(p, L"Thumbnail") == L"40 x 30");
    CHECK(!hasDetail(p, L"Note"));
    CHECK(p.width == 64 && p.height == 48 && p.channels == 4);

    const auto thumb = thumbnailOf(doc, 256);
    CHECK(thumb.width == 40 && thumb.height == 30);
    expectPixel(thumb, 20, 15, {0x20, 0x80, 0xc0, 255});
    const auto preview = take(doc.handler->render_preview(doc, 256));
    validate(preview, 256);
    CHECK(preview.width == 256 && preview.height == 256 && colors(preview) > 6);
}

EVE_TEST(container_pdn_a_larger_thumbnail_is_scaled_down) {
    if (!handled(".pdn")) return;
    const auto doc = pdn(pdnFile(800, 400, 1, "4.3.0", solidPng(400, 200, 0xc04020)));
    const auto thumb = thumbnailOf(doc, 100);
    CHECK(thumb.width == 100 && thumb.height == 50);
    expectPixel(thumb, 20, 10, {0xc0, 0x40, 0x20, 255});
    CHECK(detail(propertiesOf(doc), L"Thumbnail") == L"400 x 200");
}

EVE_TEST(container_pdn_a_file_without_a_usable_thumbnail_gives_a_card) {
    if (!handled(".pdn")) return;
    const std::string head = R"(<pdnImage width="32" height="16" layers="2" savedWithVersion="3.36">)";
    const std::string variants[]{
        R"(<pdnImage width="32" height="16" layers="2" savedWithVersion="3.36" />)",
        head + R"(<custom><thumb png="" /></custom></pdnImage>)",
        head + R"(<custom><thumb /></custom></pdnImage>)",
        head + R"(<custom><thumb png="@@ not base64 @@" /></custom></pdnImage>)",
        head + thumbElement(bytes("plain text that is not a picture")) + "</pdnImage>",
        // pictures that claim to be far larger than anything a thumbnail is
        head + thumbElement(pngWithSize(solidPng(8, 8, 0xff0000), 60000, 60000)) + "</pdnImage>",
        head + thumbElement(pngWithSize(solidPng(8, 8, 0xff0000), 20000, 20000)) + "</pdnImage>",
    };
    for (const auto& xml : variants) {
        const auto doc = pdn(pdnFile(xml));
        const auto p = propertiesOf(doc);
        CHECK(detail(p, L"Note") == L"Saved without a thumbnail");
        CHECK(detail(p, L"Image size") == L"32 x 16" && detail(p, L"Layers") == L"2");
        CHECK(!hasDetail(p, L"Thumbnail"));
        CHECK(p.width == 32 && p.height == 16);
        const auto icon = thumbnailOf(doc, 128);
        CHECK(icon.width == 128 && icon.height == 128);
        validate(icon, 128);
        validate(take(doc.handler->render_preview(doc, 256)), 256);
    }
}

EVE_TEST(container_pdn_facts_are_validated) {
    if (!handled(".pdn")) return;
    struct Case {
        std::string_view attributes;
        std::wstring size, layers, saved;
        UINT width, height;   // what the properties report: the attributes when they are usable, the thumbnail otherwise
    };
    const Case cases[]{
        {R"(width="64" height="48" layers="3" savedWithVersion="4.3.0")", L"64 x 48", L"3", L"Paint.NET 4.3.0", 64, 48},
        {R"(savedWithVersion="4.3.0" layers="3" height="48" width="64" other="x")", L"64 x 48", L"3", L"Paint.NET 4.3.0", 64, 48},
        {R"(width="064" height="0048")", L"64 x 48", L"", L"", 64, 48},
        {R"(width="0" height="48" layers="1")", L"", L"1", L"", 8, 8},
        {R"(width="64" height="0")", L"", L"", L"", 8, 8},
        {R"(width="abc" height="48")", L"", L"", L"", 8, 8},
        {R"(width="64 " height="48")", L"", L"", L"", 8, 8},
        {R"(width="-64" height="48")", L"", L"", L"", 8, 8},
        {R"(width="+64" height="48")", L"", L"", L"", 8, 8},
        {R"(width="6.4e1" height="48")", L"", L"", L"", 8, 8},
        {R"(width="65535" height="65535")", L"65535 x 65535", L"", L"", 65535, 65535},
        {R"(width="65536" height="8")", L"", L"", L"", 8, 8},
        {R"(width="99999999999999999999" height="8")", L"", L"", L"", 8, 8},
        {R"(width="64")", L"", L"", L"", 8, 8},
        {R"(height="48")", L"", L"", L"", 8, 8},
        {R"(width="64" height="48" layers="")", L"64 x 48", L"", L"", 64, 48},
        {R"(width="64" height="48" layers="0")", L"64 x 48", L"0", L"", 64, 48},
        {R"(width="64" height="48" layers="65535")", L"64 x 48", L"65535", L"", 64, 48},
        {R"(width="64" height="48" layers="65536")", L"64 x 48", L"", L"", 64, 48},
        {R"(width="64" height="48" layers="1e3")", L"64 x 48", L"", L"", 64, 48},
        {R"(width="64" height="48" savedWithVersion="")", L"64 x 48", L"", L"", 64, 48},
        {R"(width="64" height="48" savedWithVersion="4.0 &amp; more")", L"64 x 48", L"", L"Paint.NET 4.0 & more", 64, 48},
        // Text from a file is cut at 40 characters.
        {R"(width="64" height="48" savedWithVersion="4.0.21 and a very long text that goes on and on and on")", L"64 x 48", L"",
         L"Paint.NET 4.0.21 and a very long text that goes on\u2026", 64, 48},
    };
    const auto thumb = thumbElement(solidPng(8, 8, 0xff0000));
    for (const auto& c : cases) {
        const auto p = propertiesOf(pdn(pdnFile(std::format("<pdnImage {}>{}</pdnImage>", c.attributes, thumb))));
        CHECK(detail(p, L"Image size") == c.size);
        CHECK(detail(p, L"Layers") == c.layers && hasDetail(p, L"Layers") == !c.layers.empty());
        CHECK(detail(p, L"Saved with") == c.saved);
        CHECK(detail(p, L"Thumbnail") == L"8 x 8");
        CHECK(p.width == c.width && p.height == c.height && p.channels == 4);
    }
}

EVE_TEST(container_pdn_reads_real_world_xml) {
    if (!handled(".pdn")) return;
    const std::string thumb = thumbElement(solidPng(24, 16, 0x336699));
    const std::string bodies[]{
        // What Paint.NET writes: one line, the thumbnail first, the user metadata behind it.
        R"(<pdnImage width="64" height="48" layers="2" savedWithVersion="4.3.12">)" + thumb +
            R"(<userMetadata><item key="a" value="b" /></userMetadata></pdnImage>)",
        // A byte order mark, the XML declaration, comments and another attribute order.
        "\xEF\xBB\xBF<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n<!-- saved by hand -->\r\n"
        "<pdnImage layers=\"2\" height=\"48\" width=\"64\" savedWithVersion=\"4.3.12\" foo=\"bar\">\r\n  <userMetadata />\r\n  " +
            thumb + "\r\n</pdnImage>\r\n",
        // Namespaces are declared and used.
        R"(<p:pdnImage xmlns:p="urn:pdn" width="64" height="48" layers="2" savedWithVersion="4.3.12"><p:custom>)" +
            std::format(R"(<p:thumb png="{}" />)", base64(solidPng(24, 16, 0x336699))) + "</p:custom></p:pdnImage>",
    };
    for (const auto& xml : bodies) {
        const auto doc = pdn(pdnFile(xml));
        const auto p = propertiesOf(doc);
        CHECK(detail(p, L"Image size") == L"64 x 48" && detail(p, L"Layers") == L"2");
        CHECK(detail(p, L"Saved with") == L"Paint.NET 4.3.12");
        CHECK(detail(p, L"Thumbnail") == L"24 x 16");
        expectPixel(thumbnailOf(doc, 256), 12, 8, {0x33, 0x66, 0x99, 255});
    }
}

EVE_TEST(container_pdn_hostile_headers_fail_cleanly) {
    if (!handled(".pdn")) return;
    const std::string_view root = R"(<pdnImage width="8" height="8" layers="1" />)";
    CHECK(failureOf(header(static_cast<uint32_t>(root.size()), root)).empty());
    // The length of the XML: zero, beyond the 4 MiB a header can be, beyond the file.
    CHECK(failureOf(header(0, root)) == corrupt);
    CHECK(failureOf(header(0xffffff, root)) == corrupt);
    CHECK(failureOf(header(0x400001, root)) == corrupt);
    CHECK(failureOf(header(0x400000, root)) == "Truncated file");
    CHECK(failureOf(header(static_cast<uint32_t>(root.size()) + 1, root)) == "Truncated file");
    CHECK(failureOf(header(0x10000, root)) == "Truncated file");

    const std::string_view bodies[]{
        "this is not XML at all",
        "<pdnImage width=\"8\" height=\"8\"",
        R"(<pdnFile width="8" height="8" layers="1" />)",
        R"(<!DOCTYPE pdnImage [<!ENTITY a "b">]><pdnImage width="8" height="8" layers="1" />)",
        // An entity expansion bomb: documents that declare entities are refused outright.
        R"(<!DOCTYPE lolz [<!ENTITY lol "lol"><!ENTITY lol2 "&lol;&lol;&lol;&lol;&lol;&lol;&lol;&lol;&lol;&lol;">]>)"
        R"(<pdnImage width="8" height="8" layers="&lol2;" />)",
        "\x01\x02\x03\x04\x05\x06\x07\x08\xff\xfe\xfd",
    };
    for (const auto body : bodies) CHECK(failureOf(pdnFile(body)) == corrupt);
}

EVE_TEST(container_pdn_keeps_the_facts_of_damaged_xml) {
    if (!handled(".pdn")) return;
    // The root element and its attributes read before the damage is met.
    std::string flood = R"(<pdnImage width="5" height="6" layers="1">)";
    for (int i = 0; i < 5000; ++i) flood += "<a/>";
    flood += thumbElement(solidPng(8, 8, 0xff0000)) + "</pdnImage>";
    const std::string damaged[]{
        R"(<pdnImage width="5" height="6" layers="1"><custom><thumb png="AAAA)",
        R"(<pdnImage width="5" height="6" layers="1"><custom></pdnImage>)",
        R"(<pdnImage width="5" height="6" layers="1" /><pdnImage width="9" height="9" />)",
        R"(<pdnImage width="5" height="6" layers="1" />)" + std::string(3, '\0'),
        flood,
    };
    for (const auto& xml : damaged) {
        const auto p = propertiesOf(pdn(pdnFile(xml)));
        CHECK(detail(p, L"Image size") == L"5 x 6" && detail(p, L"Layers") == L"1");
        CHECK(detail(p, L"Note") == L"Saved without a thumbnail");
    }
}

EVE_TEST(container_pdn_a_picture_that_cannot_be_decoded_still_gives_a_card) {
    if (!handled(".pdn")) return;
    // A picture with a header and no pixel data at all is refused when it is opened.
    const auto doc = pdn(pdnFile(64, 48, 1, "4.3.0", pngOf(300, 150, {})));
    const auto p = propertiesOf(doc);
    CHECK(detail(p, L"Image size") == L"64 x 48");
    CHECK(detail(p, L"Note") == L"Saved without a thumbnail");
    CHECK(!hasDetail(p, L"Thumbnail"));
    const auto icon = thumbnailOf(doc, 128);
    validate(icon, 128);
    CHECK(icon.width == 128 && icon.height == 128);
    const auto preview = take(doc.handler->render_preview(doc, 256));
    validate(preview, 256);
    CHECK(preview.width == 256 && preview.height == 256 && colors(preview) > 6);

    // The decoder is lenient with pixel data that is short or damaged: whatever it gives, the picture stays
    // valid, the facts stay, and nothing throws.
    const Buffer damaged[]{pngWithSize(solidPng(8, 8, 0xff0000), 300, 150), pngDamaged(solidPng(40, 30, 0x2080c0)),
                           pngOf(300, 150, filler(100)), pngOf(300, 150, zlibPack(filler(4000)))};
    size_t which = 0;
    for (const auto& png : damaged) {
        const auto context = std::format("damaged picture {}", which++);
        try {
            const auto weak = pdn(pdnFile(64, 48, 1, "4.3.0", png));
            CHECK(detail(propertiesOf(weak), L"Image size") == L"64 x 48");
            // A lenient decoder may hand back blank pixels for the damaged part: the bitmap only has to be well formed.
            const auto thumb = thumbnailOf(weak, 128);
            CHECK(thumb.width && thumb.height && thumb.width <= 128 && thumb.height <= 128);
            for (size_t i = 0; i < size_t(thumb.width) * thumb.height; ++i) {
                const auto* px = thumb.bits + 4 * i;
                CHECK(px[0] <= px[3] && px[1] <= px[3] && px[2] <= px[3]);
            }
            const auto card = take(weak.handler->render_preview(weak, 256));
            validate(card, 256);
            CHECK(card.width == 256 && card.height == 256);
        } catch (const std::exception& error) {
            throw std::runtime_error(context + ": " + error.what());
        }
    }
}

EVE_TEST(container_pdn_reads_are_bounded) {
    if (!handled(".pdn")) return;
    // A 1 GiB file whose XML header is 300 KB (a comment pads it): nothing but the header is read.
    const auto xml = std::format(R"(<pdnImage width="64" height="48" layers="1"><!--{}-->{}</pdnImage>)", std::string(300000, 'x'),
                                 thumbElement(solidPng(16, 16, 0xff0000)));
    const auto stream = std::make_shared<VirtualStream>(1ull << 30);
    stream->put(0, pdnFile(xml));
    const auto doc = openWith(".pdn", stream);
    const auto p = propertiesOf(doc);
    CHECK(detail(p, L"Thumbnail") == L"16 x 16");
    expectPixel(thumbnailOf(doc, 128), 8, 8, {255, 0, 0, 255});
    CHECK(stream->requested < MiBytes);
    CHECK(stream->largest < 512 * 1024);

    // The largest header a file can declare costs one 4 MiB read and nothing more.
    const auto huge = std::make_shared<VirtualStream>(1ull << 30);
    huge->put(0, header(0x400000, "<pdnImage />"));
    const auto hugeDoc = openWith(".pdn", huge);
    const auto result = hugeDoc.handler->read_properties(hugeDoc);
    CHECK(result && detail(*result, L"Note") == L"Saved without a thumbnail");
    CHECK(huge->requested < 8 * MiBytes);
}

EVE_TEST(container_pdn_rejects_other_content) {
    if (!handled(".pdn")) return;
    const std::string expected = "Content does not match extension";
    const Buffer contents[]{buffer("hello world, plain text"), solidPng(8, 8, 0), packZip({{"a.txt", "text"}}),
                            buffer("PDN2 and the rest of a header"), buffer("pdn3 and the rest of a header"),
                            buffer("<pdnImage width=\"8\" height=\"8\" />"), buffer("PDN3abc")};
    for (const auto& content : contents) CHECK(rejection(".pdn", content) == expected);
    CHECK(!rejection(".pdn", Buffer{}).empty());
    CHECK(rejection(".pdn", header(5, "<a/>")).empty());
}

EVE_TEST(container_pdn_french_labels) {
    if (!handled(".pdn")) return;
    const auto fr = take(Language::parse("fr"));
    const auto thumb = solidPng(40, 30, 0x2080c0);
    const auto p = propertiesOf(openFrench(".pdn", pdnFile(64, 48, 3, "4.3.0", thumb)));
    CHECK(detail(p, L"Image size") == L"64 x 48" && detail(p, L"Thumbnail") == L"40 x 30");
    const auto bare = pdnFile(R"(<pdnImage width="64" height="48" layers="3" savedWithVersion="4.3.0" />)");
    const auto note = propertiesOf(openFrench(".pdn", bare));
    CHECK(detail(note, L"Note") == fr.text(L"Saved without a thumbnail"));
    CHECK(detail(note, L"Note") == L"Enregistr\u00e9 sans miniature");
    const auto card = [](Document doc) { return take(doc.handler->render_preview(doc, 256)); };
    const auto inFrench = card(openFrench(".pdn", bare)), inEnglish = card(pdn(bare));
    CHECK(std::memcmp(inFrench.bits, inEnglish.bits, size_t(256) * 256 * 4) != 0);
    // The messages of failures are translated too.
    const auto broken = openFrench(".pdn", header(0, "<pdnImage />"));
    const auto failure = broken.handler->read_properties(broken);
    CHECK(!failure && failure.error().message == "Corrupt Paint.NET file");
    CHECK(fr.text(L"Corrupt Paint.NET file") != L"Corrupt Paint.NET file");
}

EVE_TEST(container_pdn_survives_fuzzing) {
    if (!handled(".pdn")) return;
    const auto sample = pdnFile(64, 48, 2, "4.3.0", solidPng(16, 12, 0x2080c0));
    fuzz(".pdn", sample);
    sweep(".pdn", sample, 11);
}
