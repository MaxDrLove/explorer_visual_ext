#include "t_postscript_fixtures.h"

// PostScript, EPS and Illustrator files: the DSC comment parser, the XMP and EPSI readers, and the facts the handler
// reports from them. The pictures themselves (DOS EPS previews, thumbnails, fall-back order) are in
// t_postscript_previews.cpp.
namespace {
using namespace psfx;

std::string reportEps() {
    return epsProgram({"%%Title: (Quarterly report)", "%%Creator: (CorelDRAW 2020)", "%%For: (Ada Lovelace)",
                       "%%CreationDate: (2024-05-06 07:08:09)", "%%BoundingBox: 0 0 612 792", "%%Pages: 1",
                       "%%LanguageLevel: 2"});
}

std::optional<ps::Box> boxOf(std::string_view value) {
    return ps::parseDsc("%!PS-Adobe-3.0\n%%BoundingBox: " + std::string(value) + "\n").box;
}

std::vector<std::wstring> labels(const Properties& p) {
    std::vector<std::wstring> all;
    for (const auto& entry : p.details) all.push_back(entry.first);
    return all;
}

bool sameBits(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height && std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}

// ---- DSC comments -------------------------------------------------------------------------------------------------
EVE_TEST(postscript_dsc_reads_the_header_comments) {
    const auto dsc = ps::parseDsc(lines({
        "%!PS-Adobe-3.0 EPSF-3.0", "%%Title: (Quarterly report)", "%%Creator: (CorelDRAW 2020)", "%%For: (Ada Lovelace)",
        "%%CreationDate: (2024-05-06 07:08:09)", "%%BoundingBox: 10 20 310 220", "%%HiResBoundingBox: 10.25 20.5 309.75 219.5",
        "%%Pages: 3", "%%LanguageLevel: 2", "%%EndComments"}));
    CHECK(dsc.version == "PS-Adobe-3.0 EPSF-3.0");
    CHECK(dsc.epsf && !dsc.illustrator);
    CHECK(dsc.title == "Quarterly report" && dsc.creator == "CorelDRAW 2020" && dsc.author == "Ada Lovelace");
    CHECK(dsc.date == "2024-05-06 07:08:09");
    CHECK(dsc.box && dsc.box->left == 10 && dsc.box->bottom == 20 && dsc.box->right == 310 && dsc.box->top == 220);
    CHECK(dsc.hiRes && dsc.hiRes->left == 10.25 && dsc.hiRes->top == 219.5);
    CHECK(dsc.size()->width() == 299.5 && dsc.size()->height() == 199);
    CHECK(dsc.pages == 3 && dsc.languageLevel == 2);
}

EVE_TEST(postscript_dsc_accepts_every_line_ending) {
    for (const std::string_view eol : {"\n", "\r", "\r\n"}) {
        const auto dsc = ps::parseDsc(lines({"%!PS-Adobe-3.0", "%%Title: (Map)", "%%BoundingBox: 0 0 100 50", "%%Pages: 2",
                                             "%%EndComments", "%%Creator: (Body)"}, eol));
        expect(dsc.title == "Map" && dsc.box && dsc.box->right == 100 && dsc.pages == 2 && dsc.creator.empty(),
               std::format("line ending of {} bytes", eol.size()));
    }
}

EVE_TEST(postscript_dsc_takes_atend_values_from_the_trailer) {
    const auto header = lines({"%!PS-Adobe-3.0 EPSF-3.0", "%%Title: (Late)", "%%BoundingBox: (atend)", "%%Pages: (atend)",
                               "%%EndComments"});
    CHECK(!ps::parseDsc(header).box);   // declared, but nothing supplies it
    const auto trailer = lines({"showpage", "%%Trailer", "%%BoundingBox: 0 0 200 100", "%%Pages: 7", "%%Title: (Not this one)",
                                "%%EOF", "%%Creator: (after the end)"});
    const auto dsc = ps::parseDsc(header, trailer);
    CHECK(dsc.title == "Late");   // the header's own value wins
    CHECK(dsc.box && dsc.box->right == 200 && dsc.box->top == 100);
    CHECK(dsc.pages == 7);
    CHECK(dsc.creator.empty());   // nothing is read after %%EOF
    const auto twice = lines({"%%Trailer", "%%BoundingBox: 0 0 5 5", "%%EOF", "%%Trailer", "%%BoundingBox: 0 0 6 6", "%%EOF"});
    CHECK(ps::parseDsc(header, twice).box->right == 6);   // the last trailer is the one that counts
    CHECK(!ps::parseDsc(header, "x %%Trailer\n%%BoundingBox: 0 0 9 9\n%%EOF\n").box);   // it has to start a line
}

EVE_TEST(postscript_dsc_validates_bounding_boxes) {
    const auto valid = [](std::string_view v) { return boxOf(v).has_value(); };
    const auto box = boxOf("-10 -20 30 40");
    CHECK(box && box->left == -10 && box->bottom == -20 && box->width() == 40 && box->height() == 60);
    CHECK(boxOf("+1 +2 +3 +4")->top == 4);
    CHECK(boxOf("0.5 0.25 10.5 20.25")->height() == 20);
    CHECK(boxOf("0 0 10 10 99")->right == 10);   // a fifth number is not part of the box
    for (const auto text : {"0 0 612 792", "  0   0\t10  10  ", "0 0 1e7 10", "1e-3 1e-3 2 2"})
        expect(valid(text), std::format("'{}' is a valid box", text));
    for (const auto text : {"", "0 0 0 10", "0 0 10 0", "10 10 0 0", "0 0 10", "a b c d", "0 0 nan 10", "0 0 inf 10", "0 0 -inf 10",
                            "0 0 1e8 10", "-1e8 0 10 10", "0 0 10 x", "0 0 (atend)", "(atend)"})
        expect(!valid(text), std::format("'{}' is not a box", text));
}

EVE_TEST(postscript_dsc_prefers_the_hires_box_and_falls_back_to_the_integer_one) {
    const auto both = ps::parseDsc("%!PS-Adobe-3.0\n%%BoundingBox: 0 0 596 842\n%%HiResBoundingBox: 0 0 595.2756 841.8898\n");
    CHECK(both.size()->right == 595.2756 && both.box->right == 596);
    const auto broken = ps::parseDsc("%!PS-Adobe-3.0\n%%BoundingBox: 0 0 100 50\n%%HiResBoundingBox: 0 0 0 0\n");
    CHECK(!broken.hiRes && broken.size() && broken.size()->right == 100);
    const auto only = ps::parseDsc("%!PS-Adobe-3.0\n%%HiResBoundingBox: 1 2 3 4\n");
    CHECK(!only.box && only.size() && only.size()->top == 4);
    CHECK(!ps::parseDsc("%!PS-Adobe-3.0\n%%Title: (x)\n").size());
}

EVE_TEST(postscript_dsc_keeps_the_first_value_of_a_comment) {
    const auto dsc = ps::parseDsc(lines({"%!PS-Adobe-3.0", "%%Title: (First)", "%%Title: (Second)", "%%Pages: 2", "%%Pages: 9",
                                         "%%BoundingBox: 0 0 10 10", "%%BoundingBox: 0 0 20 20"}));
    CHECK(dsc.title == "First" && dsc.pages == 2 && dsc.box->right == 10);
    const auto limits = ps::parseDsc(lines({"%!PS-Adobe-3.0", "%%Pages: 1000001", "%%LanguageLevel: 4", "%%Title"}));
    CHECK(limits.pages == 0 && limits.languageLevel == 0 && limits.title.empty());
    const auto odd = ps::parseDsc(lines({"%!PS-Adobe-3.0", "%%Pages: -3", "%%Pages: many", "%%Pages: 12 pages", "%%LanguageLevel: 3"}));
    CHECK(odd.pages == 12 && odd.languageLevel == 3);
}

EVE_TEST(postscript_strings_resolve_postscript_escapes) {
    CHECK(ps::psString("(Plain)") == "Plain");
    CHECK(ps::psString("  ( padded )  ") == "padded");
    CHECK(ps::psString("(Nested (parentheses) stay)") == "Nested (parentheses) stay");
    CHECK(ps::psString("(Escaped \\( and \\) and \\\\)") == "Escaped ( and ) and \\");
    CHECK(ps::psString("(Tab\\tand\\nnewline)") == "Tab and newline");
    CHECK(ps::psString("(\\101\\102\\103)") == "ABC");
    CHECK(ps::psString("(caf\\351)") == "caf\xE9");
    CHECK(ps::psString("(a\\\nb)") == "ab");       // a backslash before a line end continues the string
    CHECK(ps::psString("(a\\\r\nb)") == "ab");
    CHECK(ps::psString("(\\q)") == "q");
    CHECK(ps::psString("(first) (second)") == "first");
    CHECK(ps::psString("(unterminated") == "unterminated");
    CHECK(ps::psString("()") == "");
    CHECK(ps::psString("  Bare text  ") == "Bare text");
    CHECK(ps::psString("Bare (with parentheses)") == "Bare (with parentheses)");
    CHECK(ps::psString("(" + std::string(2000, 'x') + ")").size() == 512);
    CHECK(ps::psString(std::string(2000, 'x')).size() == 512);
}

EVE_TEST(postscript_dsc_reads_only_the_header_comments) {
    const auto ended = ps::parseDsc(lines({"%!PS-Adobe-3.0", "%%Title: (Head)", "%%EndComments", "%%Creator: (Body)"}));
    CHECK(ended.title == "Head" && ended.creator.empty());
    const auto cut = ps::parseDsc(lines({"%!PS-Adobe-3.0", "%%Title: (Head)", "/x 1 def", "%%Creator: (Body)"}));
    CHECK(cut.title == "Head" && cut.creator.empty());
    const auto loose = ps::parseDsc(lines({"%!PS-Adobe-3.0", "", "% an ordinary comment", "%%+ continuation", "%%Title: (Loose)"}));
    CHECK(loose.title == "Loose");

    std::string deep = "%!PS-Adobe-3.0\n";
    for (int i = 0; i < 3000; ++i) deep += "%% filler\n";
    CHECK(ps::parseDsc(deep + "%%Title: (Still read)\n").title == "Still read");
    for (int i = 0; i < 3000; ++i) deep += "%% filler\n";
    CHECK(ps::parseDsc(deep + "%%Title: (Too far)\n").title.empty());
}

EVE_TEST(postscript_dsc_bare_programs_declare_no_version) {
    const auto bare = ps::parseDsc("%!PS\n%%Title: (Bare)\n");
    CHECK(bare.title == "Bare" && bare.version.empty() && !bare.epsf);
    CHECK(ps::parseDsc("%!PS-Adobe-2.0\n").version == "PS-Adobe-2.0");
    CHECK(ps::parseDsc("%!PS-Adobe-3.0 EPSF-3.0\n").epsf);
    CHECK(!ps::parseDsc("%!PS-Adobe-3.0 Resource-Font\n").epsf);
    CHECK(ps::parseDsc("%PDF-1.4\n%%Title: (x)\n").title.empty());
    CHECK(ps::parseDsc("\n%!PS-Adobe-3.0\n%%Title: (x)\n").title.empty());   // the caller finds the start of the program
    CHECK(ps::parseDsc("").title.empty());
}

EVE_TEST(postscript_dsc_recognises_illustrator_files) {
    const auto creator = ps::parseDsc("%!PS-Adobe-3.0\n%%Creator: Adobe Illustrator(R) 16.0\n%%EndComments\n");
    CHECK(creator.illustrator && creator.creator == "Adobe Illustrator(R) 16.0");
    CHECK(ps::parseDsc("%!PS-Adobe-3.0\n%%Creator: (Adobe Illustrator(R) 9.0)\n").illustrator);
    CHECK(ps::parseDsc("%!PS-Adobe-3.0\n%AI5_FileFormat 3\n%%EndComments\n").illustrator);
    CHECK(!ps::parseDsc("%!PS-Adobe-3.0\n%%Creator: (Ghostscript)\n%%For: (Illustrator)\n").illustrator);
    CHECK(ps::parseDsc("%!PS-Adobe-3.0\n%%Creator: (atend)\n%%EndComments\n", "%%Trailer\n%%Creator: (Adobe Illustrator)\n%%EOF\n")
              .illustrator);
}

EVE_TEST(postscript_dsc_parsing_is_bounded_on_hostile_text) {
    const auto start = std::chrono::steady_clock::now();
    const std::string banner = "%!PS-Adobe-3.0\n";
    CHECK(ps::parseDsc(banner + "%%Title: (" + std::string(4 * MiB, 'x')).title.size() == 512);   // never closed, never ends
    CHECK(ps::parseDsc(banner + "%%Title: " + std::string(4 * MiB, '(')).title.size() <= 512);
    std::string many = banner;
    for (int i = 0; i < 200000; ++i) many += "%%Pages: 1\n";
    CHECK(ps::parseDsc(many).pages == 1);
    std::string trailer;
    for (int i = 0; i < 100000; ++i) trailer += "x%%Trailer";
    CHECK(!ps::parseDsc(banner + "%%BoundingBox: (atend)\n", trailer).box);
    for (int i = 0; i < 100000; ++i) trailer += "\n%%Trailer";
    CHECK(!ps::parseDsc(banner, trailer).box);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
}

// ---- XMP metadata and its thumbnails ------------------------------------------------------------------------------------
EVE_TEST(postscript_xmp_reads_the_descriptive_fields_and_the_thumbnail) {
    const auto& jpeg = gray(200, 100, 120);
    Xmp x;
    x.title = "Cover &amp; back";
    x.creator = "Adobe Illustrator 28.4 (Windows)";
    x.created = "2024-03-05T10:11:12+01:00";
    x.images = {thumbnailText(jpeg)};
    const auto xmp = ps::parseXmp(xmpPacket(x));
    CHECK(xmp.title == "Cover & back");
    CHECK(xmp.creator == x.creator && xmp.created == x.created);
    CHECK(xmp.thumbnails.size() == 1);
    CHECK(xmp.thumbnails[0].width == 200 && xmp.thumbnails[0].height == 100);   // from the JPEG, not from xmpGImg:width
    CHECK(xmp.thumbnails[0].jpeg == jpeg);
    CHECK(ps::parseXmp("no metadata here").thumbnails.empty());
    CHECK(ps::parseXmp("").title.empty());
}

EVE_TEST(postscript_xmp_accepts_every_base64_layout) {
    const auto& jpeg = gray(160, 120, 70);
    const std::vector<std::pair<std::string, std::string>> layouts{
        {"one line", base64(jpeg)},
        {"&#xA; after 76", base64(jpeg, 76, "&#xA;")},
        {"&#x0A; after 76", base64(jpeg, 76, "&#x0A;")},
        {"&#10; after 64", base64(jpeg, 64, "&#10;")},
        {"CRLF after 76", base64(jpeg, 76, "\r\n")},
        {"indented lines", base64(jpeg, 60, "\n    ")},
        {"spaces", base64(jpeg, 4, " ")},
        {"surrounded by line breaks", "\n" + base64(jpeg, 76, "&#xA;") + "\n"},
    };
    for (const auto& [name, text] : layouts) {
        Xmp x;
        x.images = {text};
        const auto xmp = ps::parseXmp(xmpPacket(x));
        expect(xmp.thumbnails.size() == 1 && xmp.thumbnails[0].jpeg == jpeg, name);
    }
}

EVE_TEST(postscript_xmp_skips_damaged_thumbnails) {
    const auto& good = gray(160, 120, 70);
    const auto text = thumbnailText(good);
    std::string illegal = text;
    illegal[20] = '!';
    const std::vector<std::pair<std::string, std::string>> damaged{
        {"an illegal character", illegal},
        {"a PNG instead of a JPEG", base64(solidPng(16, 16, 0x336699))},
        {"a named entity", text.substr(0, 40) + "&nbsp;" + text.substr(40)},
        {"an unterminated reference", text.substr(0, 40) + "&#" + text.substr(40)},
        {"an empty element", ""},
        {"white space only", "  \n  "},
        {"a truncated header", text.substr(0, 17)},
        {"words", "thumbnail"},
        {"bytes that are not a JPEG", base64(buffer(std::string(400, 'B')))},
        {"text over the size limit", std::string(1'600'000, 'A')},
        {"data over the size limit", std::string(1'450'000, 'A')},
    };
    for (const auto& [name, broken] : damaged) {
        Xmp x;
        x.images = {broken};
        expect(ps::parseXmp(xmpPacket(x)).thumbnails.empty(), name);
        x.images = {broken, text};   // a good one behind the bad one is still found
        const auto xmp = ps::parseXmp(xmpPacket(x));
        expect(xmp.thumbnails.size() == 1 && xmp.thumbnails[0].jpeg == good, name + " (followed by a good thumbnail)");
    }
}

EVE_TEST(postscript_xmp_keeps_at_most_four_thumbnails_from_three_packets) {
    Xmp crowded;
    for (UINT i = 0; i < 6; ++i) crowded.images.push_back(thumbnailText(gray(40 + 8 * i, 30, 100)));
    const auto four = ps::parseXmp(xmpPacket(crowded));
    CHECK(four.thumbnails.size() == 4);
    for (UINT i = 0; i < 4; ++i) CHECK(four.thumbnails[i].width == 40 + 8 * i);

    std::string text;
    for (UINT i = 0; i < 4; ++i) {
        Xmp one;
        one.title = "Packet " + std::to_string(i + 1);
        one.images = {thumbnailText(gray(50 + 10 * i, 30, 100))};
        text += xmpPacket(one) + "\n";
    }
    const auto three = ps::parseXmp(text);
    CHECK(three.title == "Packet 1");
    CHECK(three.thumbnails.size() == 3 && three.thumbnails[2].width == 70);
}

EVE_TEST(postscript_xmp_reads_the_attribute_form_and_entities) {
    Xmp x;
    x.attributes = true;
    x.title = "Caf&#xE9; &lt;b&gt; &quot;x&quot; &apos;y&apos; &#65;";
    x.creator = "Tool &amp; Co";
    x.created = "2020-01-02";
    const auto xmp = ps::parseXmp(xmpPacket(x));
    CHECK(xmp.title == "Caf\xC3\xA9 <b> \"x\" 'y' A");
    CHECK(xmp.creator == "Tool & Co" && xmp.created == "2020-01-02");
    x.attributes = false;
    x.title = "AT&bogus;T &#xD800; &#x110000; &#;";
    CHECK(ps::parseXmp(xmpPacket(x)).title == "AT&bogus;T &#xD800; &#x110000; &#;");   // unknown and invalid references stay as typed
}

EVE_TEST(postscript_xmp_parsing_is_linear_on_hostile_markup) {
    const auto start = std::chrono::steady_clock::now();
    const std::string begin = "<?xpacket begin=\"\"?>";
    std::string unclosed = begin;
    for (int i = 0; i < 200000; ++i) unclosed += "<xmpGImg:image>";
    CHECK(ps::parseXmp(unclosed).thumbnails.empty());
    std::string balanced = begin;
    for (int i = 0; i < 100000; ++i) balanced += "<xmpGImg:image>QUJD</xmpGImg:image><dc:title><rdf:li>";
    CHECK(ps::parseXmp(balanced).thumbnails.empty());
    std::string packets;
    for (int i = 0; i < 50000; ++i) packets += begin + "<xmp:CreatorTool>x";
    CHECK(ps::parseXmp(packets).creator.empty());
    std::string tags = begin;
    for (int i = 0; i < 100000; ++i) tags += "<dc:title ";
    CHECK(ps::parseXmp(tags).title.empty());
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
}

// ---- EPSI bitmaps ---------------------------------------------------------------------------------------------------------
EVE_TEST(postscript_epsi_decodes_every_bit_depth) {
    for (const UINT depth : {1u, 2u, 4u, 8u}) {
        const UINT w = 13, h = 5, levels = (1u << depth) - 1;   // 13 columns: the rows are padded to whole bytes
        const auto value = [&](UINT x, UINT y) { return (x * 3 + y * 5) % (levels + 1); };
        const auto rows = packRows(w, h, depth, value);
        for (const size_t perLine : {size_t{1}, size_t{7}, size_t{16}, size_t{4096}})
            for (const std::string_view eol : {"\n", "\r\n", "\r"}) {
                const auto parsed = ps::parsePreview("%!PS-Adobe-3.0 EPSI-3.0\n%%EndComments\n" +
                                                     epsiSection(w, h, depth, rows, perLine, eol) + "%%EndProlog\n");
                const auto what = std::format("{}-bit, {} bytes per line", depth, perLine);
                expect(parsed && parsed->width == w && parsed->height == h && parsed->depth == depth && parsed->rows == rows, what);
                const auto pixels = ps::grayPixels(w, h, depth, parsed->rows);
                expect(pixels.size() == size_t(w) * h, what);
                for (UINT y = 0; y < h; ++y)
                    for (UINT x = 0; x < w; ++x)
                        expect(std::to_integer<unsigned>(pixels[size_t(y) * w + x]) == value(x, y) * 255 / levels,
                               std::format("{} at {}, {}", what, x, y));
            }
    }
}

EVE_TEST(postscript_epsi_accepts_lower_case_hex_and_spaces) {
    const auto parsed = ps::parsePreview("%%BeginPreview: 4 2 8 2\n%00 7f ff 10\n%aa Bb cC 01\n%%EndPreview\n");
    CHECK(parsed && parsed->rows.size() == 8);
    const auto pixels = ps::grayPixels(4, 2, 8, parsed->rows);
    CHECK(std::to_integer<int>(pixels[1]) == 0x7F && std::to_integer<int>(pixels[4]) == 0xAA && std::to_integer<int>(pixels[7]) == 1);
    // the declared line count is only a hint, and data beyond the bitmap is ignored
    CHECK(ps::parsePreview("%%BeginPreview: 2 2 8 99\n%00010203\n%%EndPreview\n")->rows.size() == 4);
    CHECK(ps::parsePreview("%%BeginPreview: 2 1 8 1\n%0001\n%0203\n%04\n%%EndPreview\n")->rows.size() == 2);
}

EVE_TEST(postscript_epsi_ignores_keywords_that_do_not_start_a_line) {
    const auto parsed = ps::parsePreview("junk %%BeginPreview: 9 9 9 9\n%%BeginPreview: 1 1 8 1\n%7F\n%%EndPreview\n");
    CHECK(parsed && parsed->width == 1 && parsed->rows.size() == 1);
    CHECK(!ps::parsePreview("x%%BeginPreview: 1 1 8 1\n%7F\n%%EndPreview\n"));
    CHECK(!ps::parsePreview(""));
    CHECK(!ps::parsePreview("%%EndPreview"));
}

EVE_TEST(postscript_epsi_rejects_damaged_sections) {
    const auto rejected = [](std::string_view text) { return !ps::parsePreview(text); };
    const std::vector<std::pair<std::string, std::string>> damaged{
        {"no numbers", "%%BeginPreview:\n%00\n%%EndPreview\n"},
        {"three numbers", "%%BeginPreview: 1 1 8\n%00\n%%EndPreview\n"},
        {"words for numbers", "%%BeginPreview: a b c d\n%00\n%%EndPreview\n"},
        {"depth 0", "%%BeginPreview: 1 1 0 1\n%00\n%%EndPreview\n"},
        {"depth 3", "%%BeginPreview: 1 1 3 1\n%00\n%%EndPreview\n"},
        {"depth 16", "%%BeginPreview: 1 1 16 1\n%0000\n%%EndPreview\n"},
        {"zero width", "%%BeginPreview: 0 1 8 1\n%00\n%%EndPreview\n"},
        {"zero height", "%%BeginPreview: 1 0 8 1\n%00\n%%EndPreview\n"},
        {"width over the limit", "%%BeginPreview: 16385 1 8 1\n%00\n%%EndPreview\n"},
        {"over 16 Mpx", "%%BeginPreview: 16384 1025 8 1\n%00\n%%EndPreview\n"},
        {"a negative width", "%%BeginPreview: -4 1 8 1\n%00\n%%EndPreview\n"},
        {"a letter in the data", "%%BeginPreview: 2 1 8 1\n%00ZZ\n%%EndPreview\n"},
        {"a line that is not a comment", "%%BeginPreview: 2 1 8 1\n%00\n0102\n%%EndPreview\n"},
        {"a blank line", "%%BeginPreview: 2 1 8 1\n%00\n\n%01\n%%EndPreview\n"},
        {"too little data", "%%BeginPreview: 2 2 8 1\n%000102\n%%EndPreview\n"},
        {"an odd nibble at the end", "%%BeginPreview: 2 1 8 1\n%000\n%%EndPreview\n"},
        {"no data", "%%BeginPreview: 2 2 8 2\n%%EndPreview\n"},
        {"a huge bitmap and no data", "%%BeginPreview: 16384 1024 8 1\n"},
    };
    for (const auto& [name, text] : damaged) expect(rejected(text), name);
}

EVE_TEST(postscript_gray_pixels_validate_their_input) {
    const Buffer rows(64);
    CHECK(ps::grayPixels(8, 8, 8, rows).size() == 64);
    CHECK(ps::grayPixels(8, 8, 8, Bytes(rows).first(63)).empty());   // one byte short
    CHECK(ps::grayPixels(8, 8, 1, Bytes(rows).first(8)).size() == 64);
    CHECK(ps::grayPixels(8, 8, 1, Bytes(rows).first(7)).empty());
    for (const UINT depth : {0u, 3u, 5u, 16u, 32u}) expect(ps::grayPixels(8, 8, depth, rows).empty(), std::format("depth {}", depth));
    CHECK(ps::grayPixels(0, 8, 8, rows).empty() && ps::grayPixels(8, 0, 8, rows).empty());
    CHECK(ps::grayPixels(40000, 1, 8, rows).empty());   // past the image limits
    const Buffer oneBit{std::byte{0xC0}}, twoBit{std::byte{0x6C}};   // 11000000 and 01101100
    const auto white = ps::grayPixels(2, 1, 1, oneBit);
    CHECK(white.size() == 2 && std::to_integer<int>(white[0]) == 255 && std::to_integer<int>(white[1]) == 255);
    const auto four = ps::grayPixels(4, 1, 2, twoBit);
    CHECK(four.size() == 4 && std::to_integer<int>(four[0]) == 85 && std::to_integer<int>(four[1]) == 170 &&
          std::to_integer<int>(four[2]) == 255 && std::to_integer<int>(four[3]) == 0);
}

// ---- The handler: what a file without a picture reports ---------------------------------------------------------------
EVE_TEST(postscript_program_start_tolerates_a_few_leading_bytes) {
    CHECK(ps::programStart("%!PS-Adobe-3.0") == 0);
    CHECK(ps::programStart("\xEF\xBB\xBF%!PS") == 3);
    CHECK(ps::programStart("\r\n\r\n%!PS") == 4);
    CHECK(ps::programStart("\x04%!PS") == 1);   // the Ctrl-D that some printer drivers put first
    CHECK(ps::programStart("Hello") == std::string_view::npos);
    CHECK(ps::programStart("%PDF-1.4") == std::string_view::npos);
    CHECK(ps::programStart("") == std::string_view::npos);
    CHECK(ps::programStart(std::string(200, ' ') + "%!PS") == std::string_view::npos);
}

EVE_TEST(postscript_probe_accepts_only_postscript_family_content) {
    if (!postScriptBuilt()) return;
    const HandlerRegistry registry;
    const auto opens = [&](std::string_view ext, const Buffer& data) {
        return registry.open(std::string(ext), take(IByteStream::fromMemory(data))).has_value();
    };
    const auto program = reportEps();
    const auto pdf = illustratorPdf(program, xmpPacket(Xmp{}));
    const std::vector<std::pair<std::string, Buffer>> accepted{
        {"a program", buffer(program)},
        {"a program behind a BOM", buffer("\xEF\xBB\xBF" + program)},
        {"a program behind blank lines", buffer("\r\n\r\n" + program)},
        {"a program after Ctrl-D", buffer("\x04" + program)},
        {"a bare %!", buffer("%!\nshowpage\n")},
        {"a DOS EPS", dosEps(program)},
    };
    for (const auto& [name, data] : accepted) expect(opens(".eps", data), ".eps refuses " + name);
    for (const auto& [name, data] : accepted) expect(opens(".ai", data), ".ai refuses " + name);
    CHECK(opens(".ai", buffer(pdf)));
    CHECK(opens(".ai", buffer("%PDF-1.4\n...")));

    const std::vector<std::pair<std::string, Buffer>> rejected{
        {"a PDF", buffer(pdf)},
        {"plain text", buffer("Hello, world\n")},
        {"a PNG", solidPng(4, 4, 0x808080)},
        {"a percent sign only", buffer("%")},
        {"a ! without the percent", buffer("!PS-Adobe-3.0\n")},
        {"a DOS header that is too short", buffer("\xC5\xD0\xD3")},
        {"a program after a long blank run", buffer(std::string(200, ' ') + program)},
    };
    for (const auto& [name, data] : rejected) expect(!opens(".eps", data), ".eps opens " + name);
    CHECK(!opens(".ai", solidPng(4, 4, 0x808080)));
    CHECK(!opens(".ai", buffer("Hello, world\n")));
    CHECK(!opens(".ai", buffer(std::string(2000, ' ') + "%PDF-1.4")));   // %PDF- has to be near the start
}

EVE_TEST(postscript_dsc_only_files_report_their_facts) {
    if (!postScriptBuilt()) return;
    const auto doc = openEnglish(".eps", buffer(reportEps()));
    const auto p = props(doc);
    CHECK(p.comment == L"Encapsulated PostScript | 612 x 792 pt | CorelDRAW 2020");
    CHECK(p.width == 612 && p.height == 792);
    CHECK(detail(p, L"Title") == L"Quarterly report");
    CHECK(detail(p, L"Creator") == L"CorelDRAW 2020");
    CHECK(detail(p, L"Author") == L"Ada Lovelace");
    CHECK(detail(p, L"Created") == L"2024-05-06 07:08:09");
    CHECK(detail(p, L"Page size") == L"612 x 792 pt (215.9 x 279.4 mm)");
    CHECK(detail(p, L"Bounding box") == L"0 0 612 792");
    CHECK(detail(p, L"Pages") == L"1");
    CHECK(detail(p, L"Language level") == L"2");
    CHECK(detail(p, L"DSC version") == L"PS-Adobe-3.0 EPSF-3.0");
    CHECK(detail(p, L"Note") == L"No embedded preview");
    CHECK(detail(p, L"Preview").empty());
    CHECK((labels(p) == std::vector<std::wstring>{L"Title", L"Creator", L"Author", L"Created", L"Page size", L"Bounding box",
                                                  L"Pages", L"Language level", L"DSC version", L"Note"}));
}

EVE_TEST(postscript_page_size_comes_from_the_hires_box) {
    if (!postScriptBuilt()) return;
    const auto doc = openEnglish(".eps", buffer(epsProgram({"%%BoundingBox: 0 0 596 842",
                                                             "%%HiResBoundingBox: 0 0 595.2756 841.8898"})));
    const auto p = props(doc);
    CHECK(p.comment == L"Encapsulated PostScript | 595.3 x 841.9 pt");
    CHECK(detail(p, L"Page size") == L"595.3 x 841.9 pt (210 x 297 mm)");
    CHECK(detail(p, L"Bounding box") == L"0 0 596 842");
    CHECK(p.width == 595 && p.height == 842);
    const auto fractional = props(openEnglish(".eps", buffer(epsProgram({"%%BoundingBox: 10.5 20.25 30.75 40.125"}))));
    CHECK(detail(fractional, L"Bounding box") == L"10.5 20.25 30.75 40.13");
    CHECK(fractional.width == 20 && fractional.height == 20);
}

EVE_TEST(postscript_labels_follow_the_language) {
    if (!postScriptBuilt()) return;
    const auto p = props(openFrench(".eps", buffer(reportEps())));
    CHECK(detail(p, L"Titre") == L"Quarterly report");
    CHECK(detail(p, L"Créateur") == L"CorelDRAW 2020");
    CHECK(detail(p, L"Auteur") == L"Ada Lovelace");
    CHECK(detail(p, L"Création") == L"2024-05-06 07:08:09");
    CHECK(detail(p, L"Taille de page") == L"612 x 792 pt (215.9 x 279.4 mm)");
    CHECK(detail(p, L"Boîte englobante") == L"0 0 612 792");
    CHECK(detail(p, L"Niveau de langage") == L"2");
    CHECK(detail(p, L"Version DSC") == L"PS-Adobe-3.0 EPSF-3.0");
    CHECK(detail(p, L"Remarque") == L"Aucun aperçu intégré");
    CHECK(detail(p, L"Title").empty());
}

EVE_TEST(postscript_comment_text_is_decoded_and_sanitised) {
    if (!postScriptBuilt()) return;
    const auto p = props(openEnglish(".eps", buffer(epsProgram({
        "%%Title: (Caf\\351 au lait)",                  // a Windows-1252 byte
        "%%Creator: (Caf\\303\\251 Studio\\001)",       // UTF-8, then a control character
        "%%For: (evil\\342\\200\\256txt)",              // U+202E, the right-to-left override
        "%%BoundingBox: 0 0 10 10"}))));
    CHECK(detail(p, L"Title") == L"Caf\u00E9 au lait");
    CHECK(detail(p, L"Creator") == L"Caf\u00E9 Studio?");
    CHECK(detail(p, L"Author") == L"evil?txt");
    CHECK(p.comment == L"Encapsulated PostScript | 10 x 10 pt | Caf\u00E9 Studio?");
}

EVE_TEST(postscript_programs_without_comments_still_open) {
    if (!postScriptBuilt()) return;
    const auto doc = openEnglish(".eps", buffer("%!\n/Times-Roman findfont 24 scalefont setfont 72 720 moveto (Hello) show showpage\n"));
    const auto p = props(doc);
    CHECK(p.comment == L"PostScript");
    CHECK(p.width == 0 && p.height == 0);
    CHECK((labels(p) == std::vector<std::wstring>{L"Note"}));
    validate(thumb(doc, 64), 64);
    validate(take(doc.handler->render_preview(doc, 256)), 256);
}

EVE_TEST(postscript_cards_follow_the_document_and_the_language) {
    if (!postScriptBuilt()) return;
    const auto file = buffer(reportEps());
    const auto english = openEnglish(".eps", file), french = openFrench(".eps", file);
    const auto icon = thumb(english, 96);
    validate(icon, 96);
    CHECK(colors(icon) > 2);
    const auto card = take(english.handler->render_preview(english, 384));
    validate(card, 384);
    CHECK(card.width == 384 && card.height == 384 && colors(card) > 8);
    CHECK(sameBits(card, take(english.handler->render_preview(english, 384))));
    CHECK(!sameBits(card, take(french.handler->render_preview(french, 384))));
    const auto other = openEnglish(".eps", buffer(epsProgram({"%%Title: (Another title)", "%%BoundingBox: 0 0 612 792"})));
    CHECK(!sameBits(card, take(other.handler->render_preview(other, 384))));
}

EVE_TEST(postscript_illustrator_files_keep_their_metadata_in_the_pdf) {
    if (!postScriptBuilt()) return;
    Xmp x;
    x.title = "Logo";
    x.creator = "Adobe Illustrator 28.4 (Windows)";
    x.created = "2024-03-05T10:11:12+01:00";
    x.images = {thumbnailText(gray(200, 100, 120))};
    const auto program = epsProgram({"%%Creator: Adobe Illustrator(R) 28.4", "%%Title: (Logo.ai)", "%%BoundingBox: 0 0 400 200",
                                     "%%HiResBoundingBox: 0 0 399.5 200", "%AI9_PrivateDataBegin"});
    const auto doc = openEnglish(".ai", buffer(illustratorPdf(program, xmpPacket(x))));
    const auto p = props(doc);
    CHECK(p.comment == L"Adobe Illustrator | 399.5 x 200 pt");   // the tool name is not repeated
    CHECK(p.width == 400 && p.height == 200);
    CHECK(detail(p, L"Title") == L"Logo.ai");                    // the PostScript comment wins over XMP
    CHECK(detail(p, L"Creator") == L"Adobe Illustrator(R) 28.4");
    CHECK(detail(p, L"Created") == L"2024-03-05T10:11:12+01:00");   // only XMP has it
    CHECK(detail(p, L"Preview") == L"XMP JPEG 200 x 100");
    CHECK(detail(p, L"Note").empty());

    // without a PostScript title the XMP one is used
    const auto plain = epsProgram({"%%BoundingBox: 0 0 400 200"});
    const auto untitled = props(openEnglish(".ai", buffer(illustratorPdf(plain, xmpPacket(x)))));
    CHECK(detail(untitled, L"Title") == L"Logo");
    CHECK(detail(untitled, L"Creator") == L"Adobe Illustrator 28.4 (Windows)");

    const auto thumbnail = thumb(doc, 128);
    CHECK(thumbnail.width == 128 && thumbnail.height == 64 && within(level(thumbnail), 120, 6));
}

EVE_TEST(postscript_ai_files_come_in_both_flavours) {
    if (!postScriptBuilt()) return;
    // Before Illustrator CS an .ai file was a plain PostScript program.
    const auto old = props(openEnglish(".ai", buffer(lines({"%!PS-Adobe-3.0", "%%Creator: Adobe Illustrator(R) 8.0",
                                                            "%%BoundingBox: 0 0 72 36", "%%EndComments", "showpage"}))));
    CHECK(old.comment == L"Adobe Illustrator | 72 x 36 pt");
    CHECK(old.width == 72 && old.height == 36);
    // A PDF without any PostScript inside still opens, as a card.
    const auto bare = openEnglish(".ai", buffer("%PDF-1.6\n1 0 obj\n<<>>\nendobj\ntrailer\n<<>>\n%%EOF\n"));
    const auto p = props(bare);
    CHECK(p.comment == L"Adobe Illustrator");
    CHECK(detail(p, L"Note") == L"No embedded preview");
    validate(thumb(bare, 96), 96);
    validate(take(bare.handler->render_preview(bare, 256)), 256);
}
}
