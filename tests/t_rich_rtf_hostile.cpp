#include "rich_rtf_util.h"

#include <chrono>
#include <format>
#include <random>
#include <source_location>
#include <stdexcept>

// Hostile input for the RTF reader: it must neither crash nor hang nor grow without bound.
using namespace rtftest;

namespace {
// Parses `rtf`, quickly, and whatever comes back stays inside the limits of the DOM.
void survive(std::string_view rtf, std::chrono::milliseconds limit = std::chrono::milliseconds(20000),
             std::source_location where = std::source_location::current()) {
    const auto started = std::chrono::steady_clock::now();
    const auto result = eve::rich::parseRtf(tests::bytes(rtf));
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
    if (took >= limit) throw std::runtime_error(std::format("line {}: took {} ms", where.line(), took.count()));
    if (!result) return;
    CHECK(count(*result->root) <= eve::rich::kMaxNodes);
    CHECK(depth(*result->root) <= eve::rich::kMaxDepth);
}

std::string repeated(std::string_view unit, size_t times) {
    std::string out;
    out.reserve(unit.size() * times);
    for (size_t i = 0; i < times; ++i) out += unit;
    return out;
}
}

EVE_TEST(rich_rtf_hostile_groups) {
    survive("{\\rtf1 " + std::string(1 << 20, '{'));                       // a million groups that are never closed
    survive("{\\rtf1 " + std::string(1 << 20, '}'));                       // and a million stray closing braces
    survive("{\\rtf1 " + repeated("{\\b ", 200000) + "deep");              // 200,000 levels of formatting groups
    survive("{\\rtf1 " + repeated("{\\i ", 100000) + "x" + std::string(100000, '}') + "}");
    survive("{\\rtf1 " + repeated("{\\*\\x ", 100000) + "x" + std::string(100000, '}') + "}");   // nested destinations
    survive("{\\rtf1 " + repeated("{\\fonttbl{\\f0 ", 50000) + "A;");
    survive("{\\rtf1 " + repeated("{\\shp{\\*\\shpinst{\\shptxt ", 20000) + "text");                // nested text boxes
    survive("{\\rtf1 " + repeated("{\\footnote ", 50000) + "x");
    // the text below the deepest levels is kept, and deeper than the DOM allows is dropped rather than flattened
    CHECK(plain(parse("{\\rtf1 " + repeated("{\\b ", 200) + "deep}")).find(L"deep") != std::wstring::npos);
    survive("{\\rtf1 " + repeated("{\\b ", 1000) + "deep}");
}

EVE_TEST(rich_rtf_hostile_numbers) {
    survive(R"rtf({\rtf1 \bin2147483648 x\par})rtf");
    survive(R"rtf({\rtf1 \bin99999999999999999999 x\par})rtf");
    survive(R"rtf({\rtf1 \bin-5 x\par})rtf");
    survive(R"rtf({\rtf1 \bin10 abc})rtf");                                 // fewer bytes than promised
    survive(R"rtf({\rtf1\fs99999999999 x\li99999999999\ri-99999999999\fi99999999999\sb2147483647\sa-2147483648 y\par})rtf");
    survive(R"rtf({\rtf1\uc99999999999 \u99999999999 x\uc-1 \u-99999999999 y\par})rtf");
    survive(R"rtf({\rtf1\ansicpg-1\deff99999999 \f99999999 x\cf99999999 y\highlight-4 z\cb2147483648 w\par})rtf");
    survive(R"rtf({\rtf1\trowd\cellx99999999999\cellx-99999999\cellx2147483647\pard\intbl a\cell\row})rtf");
    survive(R"rtf({\rtf1\expndtw999999999 x\sl2147483647\slmult1 y\sl-2147483648 z\par})rtf");
    survive("{\\rtf1 \\fs" + std::string(1 << 18, '9') + " x\\par}");         // a parameter of a million digits
    survive("{\\rtf1 \\" + std::string(1 << 18, 'a') + " x\\par}");         // a control word of a million letters
    survive("{\\rtf1 " + repeated("\\*", 100000) + "x}");
    survive("{\\rtf1 " + repeated("\\a", 100000) + "x}");
    // a size that is nonsense does not make a nonsense page
    CHECK(text(R"rtf({\rtf1\fs99999999999 x\par})rtf") == "x|");
}

EVE_TEST(rich_rtf_hostile_encodings) {
    survive("{\\rtf1 a\\'");                                                // cut escapes
    survive("{\\rtf1 a\\'4");
    survive("{\\rtf1 a\\'zz b");
    survive("{\\rtf1 a\\");
    survive("{\\rtf1 a\\u");
    survive("{\\rtf1 a\\u-");
    survive("{\\rtf1 a\\u65");
    survive(std::string("{\\rtf1 a\0b\0c\\par\0}", 19));                      // NUL bytes
    survive("{\\rtf1 " + std::string(1 << 18, '\\'));
    survive("{\\rtf1 " + std::string(1 << 18, '\xFF'));
    survive("{\\rtf1\\ansicpg932 " + std::string(1 << 18, '\x81'));            // lead bytes without trail bytes
    survive("{\\rtf1\\ansicpg932 " + repeated("\\'81", 50000));
    survive("{\\rtf1\\ansicpg65001 " + repeated("\\'e2\\'82", 50000));
    survive("{\\rtf1 " + repeated("\\u-10179?", 50000));                   // half of a surrogate pair, over and over
    survive("{\\rtf1 " + std::string(1 << 18, '\n') + "x}");
    survive("{\\rtf1 " + repeated("\\uc0\\u8364", 50000) + "}");
    CHECK(plain(parse("{\\rtf1 a" + std::string(1000, '\xFF') + "b}")).find(L'b') != std::wstring::npos);
}

EVE_TEST(rich_rtf_hostile_pictures) {
    survive(R"rtf({\rtf1{\pict\pngblip\picwgoal2147483647\pichgoal2147483647\picscalex2147483647 89504e47}\par})rtf");
    survive(R"rtf({\rtf1{\pict\pngblip\bin2147483648 89504e47}\par})rtf");
    survive(R"rtf({\rtf1{\pict\dibitmap0\picw99999999\pich99999999 28000000ffffff7fffffff7f0100200000000000}\par})rtf");   // a DIB promising 2 GiB
    survive(R"rtf({\rtf1{\pict\wbitmap0\bmw99999999\bmh99999999\wbmbitspixel32 0000000000000000}\par})rtf");
    survive("{\\rtf1{\\pict\\pngblip " + std::string(5 << 20, 'a') + "}\\par}");       // megabytes of hex digits
    survive("{\\rtf1{\\pict\\pngblip " + std::string(5 << 20, 'g') + "}\\par}");       // and of something that is not hex
    const std::string hex = "89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c4890000000d49444154789c6364f8ffff3f0005fe02fea7359c1a0000000049454e44ae426082";
    survive("{\\rtf1 " + repeated("{\\pict\\pngblip " + hex + "}", 5000) + "}");      // thousands of pictures
    survive("{\\rtf1 " + repeated("{\\pict\\pngblip ", 100000) + "0" + std::string(100000, '}'));
    // pictures over the budget are placeholders, and the text after them is still there
    CHECK(plain(parse("{\\rtf1 " + repeated("{\\pict\\pngblip " + hex + "}", 5000) + "the end\\par}")).find(L"the end") != std::wstring::npos);
}

EVE_TEST(rich_rtf_hostile_structures) {
    std::string cells = "{\\rtf1\\trowd";
    for (int i = 0; i < 20000; ++i) cells += "\\cellx" + std::to_string(i + 1);
    cells += "\\pard\\intbl " + repeated("x\\cell ", 20000) + "\\row\\pard after\\par}";
    survive(cells);
    survive("{\\rtf1 " + repeated("\\trowd\\cellx1000\\pard\\intbl x\\cell\\row ", 5000) + "}");
    survive("{\\rtf1 " + repeated("\\trowd\\cellx1000\\pard\\intbl x\\cell", 5000) + "}");            // rows never ended
    survive("{\\rtf1 " + repeated("\\intbl\\cell\\row", 5000) + "}");                                   // cells without a row definition
    survive("{\\rtf1 " + repeated("{\\field{\\*\\fldinst HYPERLINK \"http://a.b/\"}{\\fldrslt ", 5000) + "x" + std::string(10000, '}') + "}");
    survive("{\\rtf1 " + repeated("\\par", 20000) + "}");                                                // a lot of paragraphs
    survive("{\\rtf1 " + repeated("\\page", 50000) + "x}");
    survive("{\\rtf1 " + repeated("\\tab", 10000) + "}");
    survive("{\\rtf1 " + repeated("a\\line ", 120000) + "}");                                      // more nodes than the tree may have
    survive("{\\rtf1 " + repeated("{\\*\\bkmkstart b}", 20000) + "x}");
    survive("{\\rtf1 " + repeated("{\\listtext x}", 20000) + "y\\par}");
    // the list table with an absurd number of lists and levels
    std::string lists = "{\\rtf1{\\*\\listtable";
    for (int i = 0; i < 1000; ++i) lists += "{\\list\\listid" + std::to_string(i) + repeated("{\\listlevel\\levelnfc0{\\leveltext\\'02\\'00.;}}", 20) + "}";
    lists += "}{\\*\\listoverridetable";
    for (int i = 0; i < 1000; ++i) lists += "{\\listoverride\\listid" + std::to_string(i) + "\\ls" + std::to_string(i + 1) + "}";
    lists += "}" + repeated("\\pard\\ls3\\ilvl99 x\\par", 1000) + "}";
    survive(lists);
    // a long chain of styles, replayed for every paragraph
    std::string styles = "{\\rtf1{\\stylesheet";
    for (int i = 1; i <= 500; ++i) styles += "{\\s" + std::to_string(i) + "\\sbasedon" + std::to_string(i - 1) + "\\b\\i\\fs" + std::to_string(20 + i % 30) + " S;}";
    styles += "}" + repeated("\\pard\\s500 x\\par", 3000) + "}";
    survive(styles);
}

EVE_TEST(rich_rtf_input_limit) {
    std::string big = "{\\rtf1 start\\par {\\*\\filler " + std::string(eve::rich::kMaxRtfInput, 'x') + "}\\par tail}";
    const Tree cut = parse(big);
    CHECK(cut.truncated);
    CHECK(plain(cut).find(L"start") != std::wstring::npos);
    CHECK(plain(cut).find(L"tail") == std::wstring::npos);
    CHECK(!parse("{\\rtf1 x}").truncated);
}

EVE_TEST(rich_rtf_mutations) {
    const std::string hex = "89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c4890000000d49444154789c6364f8ffff3f0005fe02fea7359c1a0000000049454e44ae426082";
    const std::string sample = R"rtf({\rtf1\ansi\ansicpg1252\deff0{\fonttbl{\f0\fswiss\fcharset0 Arial;}{\f1\fnil\fcharset2 Symbol;}{\f2\fmodern Courier New;}}
{\colortbl;\red255\green0\blue0;\red0\green0\blue255;}{\info{\title Sample}{\author A}}
{\stylesheet{\s1\sbasedon0\b\fs32 Heading;}{\*\cs2\ul Link;}}
{\*\listtable{\list\listtemplateid1{\listlevel\levelnfc0\levelstartat1{\leveltext\'02\'00.;}{\levelnumbers\'01;}\fi-360\li720}\listid1}}
{\*\listoverridetable{\listoverride\listid1\listoverridecount0\ls1}}
\pard\s1 Title\par\pard\qc\b Bold\b0\i italic\i0 caf\'e9 \u8364?\tab x\line y\par
\pard\ls1\ilvl0\li720\fi-360{\listtext 1.\tab}First\par\pard\ls1\ilvl0\li720\fi-360 Second\par
\trowd\trhdr\clcbpat1\cellx2000\clmgf\cellx4000\clmrg\cellx6000\pard\intbl H\cell M\cell\cell\row
\trowd\clvmgf\cellx2000\cellx4000\pard\intbl a\cell b\cell\row
\trowd\clvmrg\cellx2000\cellx4000\pard\intbl \cell d\cell\row
\pard{\field{\*\fldinst HYPERLINK "http://example.com/"}{\fldrslt{\cs2 link}}} {\*\bkmkstart here}x{\*\bkmkend here}
{\pict\pngblip\picwgoal300\pichgoal300 )rtf" + hex + R"rtf(}
{\shp{\*\shpinst{\shptxt Boxed\par}}}{\header Head\par}{\*\datastore 0102}\page end\par})rtf";
    CHECK(text(sample).contains("Title|"));
    std::mt19937 rng(20240229);
    for (int round = 0; round < 400; ++round) {
        std::string mutated = sample;
        const size_t size = mutated.size();
        switch (round % 6) {
        case 0: mutated.resize(rng() % (size + 1)); break;                                    // cut short
        case 1: for (int k = 0; k < 8; ++k) mutated[rng() % size] = static_cast<char>(rng()); break;
        case 2: mutated.replace(rng() % size, rng() % 24, std::string(rng() % 48, static_cast<char>(0xFF))); break;
        case 3: mutated.replace(rng() % size, rng() % 24, std::string(rng() % 48, '\0')); break;
        case 4: mutated.erase(rng() % size, rng() % 200); break;                                // a chunk lost
        default: { const size_t from = rng() % size; mutated.insert(rng() % size, mutated.substr(from, rng() % 300)); break; }   // a chunk repeated
        }
        survive(mutated, std::chrono::milliseconds(10000));
    }
    // braces and backslashes are what change the structure: damage those on purpose
    for (size_t at = 0; at < sample.size(); ++at) {
        if (sample[at] != '{' && sample[at] != '}' && sample[at] != '\\') continue;
        std::string mutated = sample;
        mutated.erase(at, 1);
        survive(mutated, std::chrono::milliseconds(10000));
        if (at % 7 == 0) {
            mutated = sample;
            mutated.insert(at, "{");
            survive(mutated, std::chrono::milliseconds(10000));
        }
    }
}
