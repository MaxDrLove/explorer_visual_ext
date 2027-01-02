#include "harness.h"
using namespace eve;
using namespace tests;

// SketchUp models (.skp, .skb): the version in the header and the thumbnail PNG stored near the start of the file.
namespace {
constexpr UINT magenta = 0xd0208c, lime = 0x6fbf2f;

std::wstring detail(const Properties& p, std::wstring_view label) {
    for (const auto& [key, value] : p.details)
        if (key == label) return value;
    return L"<missing>";
}
bool refused(const std::string& ext, const Buffer& file) {
    return !HandlerRegistry{}.open(ext, take(IByteStream::fromMemory(file)));
}
bool centreIs(const Document& d, UINT rgb, UINT side = 200) {
    const auto image = take(d.handler->render_thumbnail(d, side));
    const auto px = pixel(image, image.width / 2, image.height / 2);
    return px[0] == (rgb & 255) && px[1] == ((rgb >> 8) & 255) && px[2] == ((rgb >> 16) & 255) && px[3] == 255;
}

// FF FE FF 0E, then "SketchUp Model {version}" as UTF-16, padded like the real header.
Buffer header(std::string_view version = "21.1.332") {
    Buffer file{std::byte{0xFF}, std::byte{0xFE}, std::byte{0xFF}, std::byte{0x0E}};
    for (const char c : "SketchUp Model {" + std::string(version) + "}") {
        file.push_back(static_cast<std::byte>(c));
        file.push_back(std::byte{0});
    }
    file.resize(160);
    return file;
}
Buffer model(const Buffer& picture, std::string_view version = "21.1.332") {
    return join({header(version), Buffer(64, std::byte{0}), picture, Buffer(300, std::byte{0x5a})});
}
}

EVE_TEST(sketchup_shows_the_embedded_thumbnail_and_the_release) {
    auto d = openEnglish(".skp", model(solidPng(96, 64, magenta)));
    CHECK(d.handler->name() == "SketchUpHandler");
    CHECK(centreIs(d, magenta));
    const auto p = take(d.handler->read_properties(d));
    CHECK(p.comment == L"SketchUp 2021");
    CHECK(detail(p, L"Application") == L"SketchUp");
    CHECK(detail(p, L"Version") == L"SketchUp 2021 (21.1.332)");
    CHECK(detail(p, L"Preview size") == L"96 \u00d7 64");
    CHECK(p.width == 96 && p.height == 64);
    CHECK(detail(p, L"Note") == L"<missing>");
    validate(take(d.handler->render_preview(d, 300)), 300);
    // The backup extension is the same format.
    auto backup = openEnglish(".skb", model(solidPng(48, 48, lime)));
    CHECK(backup.handler->name() == "SketchUpHandler" && centreIs(backup, lime));
}

EVE_TEST(sketchup_names_the_release_from_the_file_version) {
    struct Case {
        const char* version;
        const wchar_t* release;
    };
    for (const auto& c : std::initializer_list<Case>{{"24.0.484", L"SketchUp 2024"}, {"13.0.4812", L"SketchUp 2013"},
                                                     {"8.0.4811", L"SketchUp 8"}, {"17.2.2555", L"SketchUp 2017"}}) {
        auto d = openEnglish(".skp", model(solidPng(16, 16, lime), c.version));
        const auto p = take(d.handler->read_properties(d));
        CHECK(p.comment == c.release);
        CHECK(detail(p, L"Version") == std::wstring(c.release) + L" (" + widen(c.version) + L")");
    }
    // A header without a usable number still describes a SketchUp model.
    for (const auto* version : {"abc", ".5", "", "1.2.3.4.5.6.7.8.9.0.1.2.3.4.5.6.7"}) {
        auto d = openEnglish(".skp", model(solidPng(16, 16, lime), version));
        const auto p = take(d.handler->read_properties(d));
        CHECK(p.comment == L"SketchUp model");
        CHECK(detail(p, L"Version") == L"<missing>");
    }
}

EVE_TEST(sketchup_without_a_thumbnail_is_a_labelled_card) {
    auto d = openEnglish(".skp", header());
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Note") == L"No embedded preview");
    CHECK(detail(p, L"Preview size") == L"<missing>" && p.width == 0);
    const auto thumb = take(d.handler->render_thumbnail(d, 128));
    validate(thumb, 128);
    CHECK(colors(thumb) > 2);
    validate(take(d.handler->render_preview(d, 256)), 256);
}

EVE_TEST(sketchup_skips_pictures_that_are_not_real_thumbnails) {
    const auto png = solidPng(64, 64, magenta);
    const auto fake = buffer(std::string("\x89PNG\r\n\x1a\n", 8) + "this is not a chunk, only bytes that follow a signature");
    // A stray signature in other data is passed over in favour of the real picture after it.
    auto d = openEnglish(".skp", join({header(), fake, Buffer(32, std::byte{0}), png}));
    CHECK(centreIs(d, magenta));
    // A picture cut short (no IEND) is not used, and neither is one whose chunk sizes lie.
    auto cut = png;
    cut.resize(cut.size() - 16);
    auto truncated = openEnglish(".skp", join({header(), cut}));
    CHECK(detail(take(truncated.handler->read_properties(truncated)), L"Note") == L"No embedded preview");
    auto lying = png;
    putBE(lying, 8, 0x7fffffff);   // the IHDR chunk claims an absurd length
    auto liar = openEnglish(".skp", join({header(), lying}));
    CHECK(detail(take(liar.handler->read_properties(liar)), L"Note") == L"No embedded preview");
    validate(take(liar.handler->render_thumbnail(liar, 96)), 96);
}

EVE_TEST(sketchup_refuses_other_files) {
    CHECK(refused(".skp", buffer("plain text pretending to be a SketchUp model")));
    CHECK(refused(".skp", Buffer{std::byte{0xFF}, std::byte{0xFE}, std::byte{0xFF}}));   // too short for the signature
    CHECK(refused(".skp", join({buffer("PK\x03\x04"), Buffer(64, std::byte{0})})));
    CHECK(refused(".skb", Buffer(64, std::byte{0xFF})));
}

EVE_TEST(sketchup_speaks_french) {
    auto d = openFrench(".skp", model(solidPng(32, 32, lime)));
    const auto p = take(d.handler->read_properties(d));
    CHECK(detail(p, L"Taille de l\u2019aper\u00e7u") == L"32 \u00d7 32");
    CHECK(detail(p, L"Taille") != L"<missing>");
    auto bare = openFrench(".skp", header());
    const auto bp = take(bare.handler->read_properties(bare));
    CHECK(detail(bp, L"Remarque") == L"Aucun aper\u00e7u int\u00e9gr\u00e9");
}

EVE_TEST(sketchup_fuzz) {
    fuzz(".skp", model(solidPng(40, 30, magenta)), 48);
    fuzz(".skp", header(), 24, 3);
}
