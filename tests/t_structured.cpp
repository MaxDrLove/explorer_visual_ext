#include "t_structured_support.h"
#include "struct_flow.h"
#include "struct_json.h"
#include "struct_model.h"

// Jupyter notebooks, the JSON reader, the text helpers and the layout engine behind them.
namespace {
using namespace tests;
using namespace tests::sdoc;
namespace sx = eve::structured;

constexpr UINT kGreen = 0x2e7d32;   // the colour of the PNG that notebooks carry

const Language& english() {
    static const Language language = take(Language::parse("en"));
    return language;
}

// ---- fixtures --------------------------------------------------------------------------------------------------
constexpr const char* kMetadata =
    R"J("metadata":{"kernelspec":{"display_name":"Python 3 (ipykernel)","language":"python","name":"python3"},)J"
    R"J("language_info":{"name":"python","version":"3.11.4","file_extension":".py"}})J";

std::string codeCell(std::string_view source, std::string_view outputs = "", int count = 1, bool array = true) {
    return std::format(R"({{"cell_type":"code","execution_count":{},"metadata":{{}},"outputs":[{}],"source":{}}})",
                       count < 0 ? "null" : std::to_string(count), outputs, sourceOf(source, array));
}
std::string markdownCell(std::string_view source, bool array = false) {
    return std::format(R"({{"cell_type":"markdown","metadata":{{}},"source":{}}})", sourceOf(source, array));
}
std::string rawCell(std::string_view source) {
    return std::format(R"({{"cell_type":"raw","metadata":{{}},"source":{}}})", sourceOf(source, false));
}
std::string notebook(const std::vector<std::string>& cells, int minor = 5) {
    std::string out = "{\"cells\":[";
    for (size_t i = 0; i < cells.size(); ++i) out += (i ? "," : "") + cells[i];
    return out + "]," + kMetadata + std::format(",\"nbformat\":4,\"nbformat_minor\":{}}}\n", minor);
}
std::string streamOutput(std::string_view name, std::string_view text) {
    return std::format(R"({{"name":"{}","output_type":"stream","text":{}}})", name, sourceOf(text, true));
}
std::string resultOutput(int count, std::string_view data) {
    return std::format(R"({{"data":{{{}}},"execution_count":{},"metadata":{{}},"output_type":"execute_result"}})", data, count);
}
std::string displayOutput(std::string_view data) {
    return std::format(R"({{"data":{{{}}},"metadata":{{}},"output_type":"display_data"}})", data);
}
std::string errorOutput(std::string_view name, std::string_view value, const std::vector<std::string>& traceback) {
    std::string lines = "[";
    for (size_t i = 0; i < traceback.size(); ++i) lines += (i ? "," : "") + jsonString(traceback[i]);
    return std::format(R"({{"ename":{},"evalue":{},"output_type":"error","traceback":{}]}})", jsonString(name), jsonString(value), lines);
}
std::string plain(std::string_view text) { return "\"text/plain\":" + jsonString(text); }
std::string png(const Buffer& data) { return "\"image/png\":\"" + base64(data, 76) + "\\n\""; }
std::string jpeg(const Buffer& data) { return "\"image/jpeg\":\"" + base64(data, 76) + "\\n\""; }

const std::vector<std::string> kTrace{
    "\x1b[0;31m---------------------------------------------------------------------------\x1b[0m",
    "\x1b[0;31mZeroDivisionError\x1b[0m                         Traceback (most recent call last)",
    "Cell \x1b[0;32mIn[4], line 1\x1b[0m\n\x1b[0;32m----> 1\x1b[0m \x1b[38;5;241m1\x1b[39m\x1b[38;5;241m/\x1b[39m\x1b[38;5;241m0\x1b[39m",
    "\x1b[0;31mZeroDivisionError\x1b[0m: division by zero"};

// One notebook with every kind of output.
std::string richNotebook(bool array = true) {
    return notebook({
        markdownCell("# Analysis of sales\nSome *intro* with `code` and a [link](https://example.org).", array),
        codeCell("import numpy as np\nprint('hi')", streamOutput("stdout", "hi\n") + "," + streamOutput("stderr", "warn\n"), 1, array),
        codeCell("np.arange(3)", resultOutput(2, plain("array([0, 1, 2])") + ",\"text/html\":\"<b>x</b>\""), 2, array),
        codeCell("plot()", displayOutput(png(solidPng(64, 48, kGreen)) + "," + plain("<Figure>")), 3, array),
        codeCell("1/0", errorOutput("ZeroDivisionError", "division by zero", kTrace), 4, array),
        rawCell("raw text")});
}

// A notebook in the older nbformat 3 layout (worksheets, `input`, `pyout`, `png` keys).
std::string legacyNotebook() {
    return R"({"metadata":{"name":"legacy"},"nbformat":3,"nbformat_minor":0,"worksheets":[{"cells":[)"
           R"({"cell_type":"heading","level":2,"metadata":{},"source":["Legacy title"]},)"
           R"({"cell_type":"code","collapsed":false,"input":["x = 1\n","x"],"language":"python","metadata":{},"outputs":[)"
           R"({"output_type":"pyout","prompt_number":2,"text":["1"],"png":")" + base64(solidPng(32, 32, kGreen)) + R"("},)"
           R"({"output_type":"stream","stream":"stdout","text":["out\n"]},)"
           R"({"output_type":"pyerr","ename":"NameError","evalue":"y","traceback":["\u001b[1;31mNameError\u001b[0m"]})"
           R"(],"prompt_number":2},)"
           R"({"cell_type":"markdown","metadata":{},"source":["plain *text*"]})"
           R"(],"metadata":{}}]})";
}

std::string numberedMarkdownNotebook(size_t cells) {
    std::vector<std::string> list;
    for (size_t i = 0; i < cells; ++i) {
        if (i % 2) list.push_back(codeCell(std::format("value_{0} = {0} * 2\nprint(value_{0})", i), streamOutput("stdout", std::format("{}\n", i * 2)), static_cast<int>(i)));
        else list.push_back(markdownCell(std::format("## Section {}\nParagraph {} with enough words to wrap over several lines when the preview is small.", i, i)));
    }
    return notebook(list);
}

std::wstring rowText(const sx::flow::Layout& layout, const sx::flow::Row& row) {
    const auto& line = layout.lines[row.line];
    return std::wstring(std::wstring_view(layout.pool).substr(line.at + row.from, row.to - row.from));
}
struct Flow {
    sx::flow::Layout layout;
    Flow() {
        layout.light = true;
        sx::flow::geometry(layout, 512);
    }
    std::vector<std::wstring> texts(sx::flow::Kind kind) const {
        std::vector<std::wstring> out;
        for (const auto& row : layout.rows)
            if (row.kind == kind) out.push_back(rowText(layout, row));
        return out;
    }
    size_t count(sx::flow::Kind kind) const {
        return static_cast<size_t>(std::ranges::count(layout.rows, kind, &sx::flow::Row::kind));
    }
};

// ---- properties ------------------------------------------------------------------------------------------------
EVE_TEST(structured_notebook_v4_properties) {
    const auto text = richNotebook();
    auto doc = openEnglishText(".ipynb", text);
    const auto p = props(doc);
    CHECK(p.lines == 6);
    CHECK(detailOrEmpty(p, L"Cells") == L"6 (1 markdown, 4 code, 1 raw)");
    CHECK(detailOrEmpty(p, L"Kernel") == L"Python 3 (ipykernel)");
    CHECK(detailOrEmpty(p, L"Kernel language") == L"python 3.11.4");
    CHECK(detailOrEmpty(p, L"nbformat") == L"4.5");
    CHECK(detailOrEmpty(p, L"Outputs") == L"5");
    CHECK(detailOrEmpty(p, L"Images") == L"1");
    CHECK(detailOrEmpty(p, L"First heading") == L"Analysis of sales");
    CHECK(p.comment == L"Analysis of sales");
}

EVE_TEST(structured_notebook_v3_worksheets) {
    auto doc = openEnglishText(".ipynb", legacyNotebook());
    const auto p = props(doc);
    CHECK(p.lines == 3);
    CHECK(detailOrEmpty(p, L"Cells") == L"3 (2 markdown, 1 code)");
    CHECK(detailOrEmpty(p, L"nbformat") == L"3");
    CHECK(detailOrEmpty(p, L"Outputs") == L"3");
    CHECK(detailOrEmpty(p, L"Images") == L"1");
    CHECK(detailOrEmpty(p, L"First heading") == L"Legacy title");
    const auto preview = page(doc, 384);
    validate(preview.bitmap, 384);
    CHECK(countColor(preview.bitmap, kGreen) > 32 * 32 * 9 / 10);   // the png output is drawn at its natural size
    const auto card = thumb(doc, 128);
    CHECK(isColor(card, card.width / 2, card.height / 2, kGreen));
}

EVE_TEST(structured_notebook_metadata_falls_back) {
    // No language_info: the kernelspec language is used; no display name: the kernel name.
    const auto text = R"({"cells":[],"metadata":{"kernelspec":{"name":"ir","language":"R"}},"nbformat":4,"nbformat_minor":0})";
    auto doc = openEnglishText(".ipynb", text);
    const auto p = props(doc);
    CHECK(detailOrEmpty(p, L"Kernel") == L"ir");
    CHECK(detailOrEmpty(p, L"Kernel language") == L"R");
    CHECK(p.lines == 0);
    CHECK(!detail(p, L"First heading"));
    validate(page(doc, 256).bitmap, 256);
    validate(thumb(doc, 256), 256);
}

EVE_TEST(structured_notebook_string_and_array_sources_match) {
    auto whole = openEnglishText(".ipynb", richNotebook(false));
    auto lines = openEnglishText(".ipynb", richNotebook(true));
    for (const UINT side : {384u, 640u}) {
        const auto a = page(whole, side), b = page(lines, side);
        validate(a.bitmap, side);
        CHECK(a.visible == b.visible && a.total == b.total);
        CHECK(identical(a.bitmap, b.bitmap));
    }
    CHECK(identical(thumb(whole, 200), thumb(lines, 200)));
}

// ---- rendering -------------------------------------------------------------------------------------------------
EVE_TEST(structured_notebook_outputs_are_drawn) {
    auto doc = openEnglishText(".ipynb", richNotebook());
    const auto& pal = sx::paletteFor(lightTheme());
    const auto first = page(doc, 640);
    validate(first.bitmap, 640);
    CHECK(countColor(first.bitmap, pal.stderrTint) > 200);          // the stderr stream
    CHECK(countColor(first.bitmap, pal.errorTint) > 400);           // the traceback
    CHECK(countColor(first.bitmap, kGreen) >= 64 * 48 * 9 / 10);    // the png at its natural size
    CHECK(countColor(first.bitmap, pal.panel) > 1000);              // code panels
    CHECK(colors(first.bitmap, 200) > 20);
}

EVE_TEST(structured_notebook_image_is_scaled_to_fit) {
    // A 2000 x 1300 picture must shrink to the preview; the scaled copy is cached between two pages.
    const auto wide = notebook({codeCell("show()", displayOutput(png(solidPng(2000, 1300, kGreen))), 1)});
    auto doc = openEnglishText(".ipynb", wide);
    const auto preview = page(doc, 512);
    validate(preview.bitmap, 512);
    const auto found = countColor(preview.bitmap, kGreen);
    CHECK(found > 20000);
    CHECK(found < 512 * 512 * 62 / 100);
    const auto again = page(doc, 512);
    CHECK(identical(preview.bitmap, again.bitmap));
}

EVE_TEST(structured_notebook_jpeg_and_unreadable_images) {
    const auto text = notebook({
        codeCell("a", displayOutput(jpeg(solidJpeg(80, 60, 200))), 1),
        codeCell("b", displayOutput("\"image/png\":\"bm90IGEgcG5n\""), 2),   // base64 of "not a png"
        codeCell("c", displayOutput("\"image/svg+xml\":\"<svg xmlns='http://www.w3.org/2000/svg'/>\""), 3),
        codeCell("d", displayOutput("\"image/svg+xml\":\"<svg/>\"," + plain("<Figure size 640x480>")), 4),
        codeCell("e", displayOutput("\"application/vnd.plotly.v1+json\":{\"data\":[]}"), 5)});
    auto doc = openEnglishText(".ipynb", text);
    const auto p = props(doc);
    CHECK(detailOrEmpty(p, L"Images") == L"2");   // the jpeg and the broken png both claim to be pictures
    const auto preview = page(doc, 512);
    validate(preview.bitmap, 512);
    CHECK(countColor(preview.bitmap, 0xc8c8c8, 8) > 80 * 60 * 8 / 10);
    const auto card = thumb(doc, 128);   // the first picture that decodes
    CHECK(isColor(card, card.width / 2, card.height / 2, 0xc8c8c8, 8));
}

EVE_TEST(structured_notebook_thumbnail_uses_the_first_image) {
    auto doc = openEnglishText(".ipynb", richNotebook());
    for (const UINT side : {96u, 200u, 256u}) {
        const auto card = thumb(doc, side);
        validate(card, side);
        CHECK(isColor(card, card.width / 2, card.height / 2, kGreen));
        CHECK(isColor(card, card.width / 4, card.height / 2, kGreen));
    }
}

EVE_TEST(structured_notebook_thumbnail_card_without_images) {
    const auto text = notebook({markdownCell("# Quarterly report\nintro"), codeCell("def total(xs):\n    return sum(xs)\nprint(total([1, 2]))", streamOutput("stdout", "3\n"), 1)});
    auto doc = openEnglishText(".ipynb", text);
    const auto card = thumb(doc, 256);
    validate(card, 256);
    CHECK(card.width == 256 && card.height == 256);
    CHECK(isColor(card, 128, 6, 0xf37726));   // Jupyter-orange title band
    CHECK(colors(card, 200) > 12);
    CHECK(!identical(card, thumb(openEnglishText(".ipynb", notebook({markdownCell("# Quarterly report\nintro")})), 256)));
    const auto other = thumb(openEnglishText(".ipynb", notebook({markdownCell("# Another title"), codeCell("x = 1", "", 1)})), 256);
    CHECK(difference(card, other) > 0.003);
    for (const UINT side : {16u, 32u, 48u, 64u}) validate(thumb(doc, side), side);
}

EVE_TEST(structured_notebook_french_labels) {
    const auto text = richNotebook();
    auto english = openEnglishText(".ipynb", text);
    auto french = openFrench(".ipynb", bytes(text));
    const auto p = props(french);
    CHECK(detailOrEmpty(p, L"Cellules") == L"6 (1 markdown, 4 code, 1 brute)");
    CHECK(detailOrEmpty(p, L"Noyau") == L"Python 3 (ipykernel)");
    CHECK(detailOrEmpty(p, L"Langage du noyau") == L"python 3.11.4");
    CHECK(detailOrEmpty(p, L"Sorties") == L"5");
    CHECK(detailOrEmpty(p, L"Premier titre") == L"Analysis of sales");
    CHECK(!detail(p, L"Cells"));
    CHECK(difference(page(english, 384).bitmap, page(french, 384).bitmap) > 0.0005);   // "6 cells" becomes "6 cellules"
    const auto untitled = openFrench(".ipynb", bytes(notebook({codeCell("x", "", 1)})));
    CHECK(thumb(untitled, 256).width == 256);
    CHECK(french.language.text(L"Invalid JSON document") != L"Invalid JSON document");
    CHECK(french.language.text(L"Not a Jupyter notebook") != L"Not a Jupyter notebook");
    CHECK(french.language.text(L"JSON document is nested too deeply") != L"JSON document is nested too deeply");
}

// ---- scrolling -------------------------------------------------------------------------------------------------
EVE_TEST(structured_notebook_scrolls_by_rows) {
    const auto text = numberedMarkdownNotebook(500);
    auto doc = openEnglishText(".ipynb", text);
    const auto top = page(doc, 512);
    validate(top.bitmap, 512);
    CHECK(top.first == 0);
    CHECK(top.visible > 10 && top.visible < 60);
    CHECK(top.total > 1500);
    const auto total = top.total;

    const auto middle = page(doc, 512, 40);
    CHECK(middle.first == 40 && middle.visible == top.visible && middle.total == total);
    CHECK(difference(top.bitmap, middle.bitmap) > 0.05);
    const auto next = page(doc, 512, 41);
    CHECK(difference(middle.bitmap, next.bitmap) > 0.01);   // one row at a time

    const auto bottom = page(doc, 512, total);   // past the end: clamped so the last page stays full
    CHECK(bottom.visible == top.visible);
    CHECK(bottom.first == total - bottom.visible);
    const auto huge = page(doc, 512, std::numeric_limits<size_t>::max() / 2);
    CHECK(huge.first == bottom.first);
    CHECK(identical(bottom.bitmap, huge.bitmap));
    const auto lastFull = page(doc, 512, total - top.visible);
    CHECK(identical(lastFull.bitmap, bottom.bitmap));
    CHECK(!identical(page(doc, 512, total - top.visible - 1).bitmap, bottom.bitmap));

    const auto large = page(doc, 1024);   // another size has its own layout
    CHECK(large.visible > top.visible && large.total != 0);
    const auto plainView = take(doc.handler->render_preview(doc, 512));
    CHECK(identical(plainView, top.bitmap));
}

EVE_TEST(structured_notebook_page_render_is_fast) {
    auto doc = openEnglishText(".ipynb", numberedMarkdownNotebook(500));
    (void)page(doc, 768);   // lays out and warms the fonts up
    // The best page of a dozen: a busy machine slows single renders down but never all of them.
    double best = 1e9;
    for (int i = 0; i < 12; ++i) {
        const auto start = std::chrono::steady_clock::now();
        (void)page(doc, 768, static_cast<size_t>(i) * 37);
        best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    std::cout << "  notebook page render: " << best << " ms" << std::endl;
    CHECK(best < 120);   // unoptimised debug build; the release build is well under 30 ms
}

EVE_TEST(structured_notebook_small_content_fits_one_page) {
    auto doc = openEnglishText(".ipynb", notebook({markdownCell("hello"), codeCell("1 + 1", resultOutput(1, plain("2")), 1)}));
    const auto preview = page(doc, 512, 7);
    CHECK(preview.total == 0);
    CHECK(preview.first == 0);
    CHECK(preview.visible >= 3);
}

EVE_TEST(structured_notebook_cell_budget) {
    std::vector<std::string> cells;
    for (int i = 0; i < 20500; ++i) cells.push_back(markdownCell("x"));
    auto doc = openEnglishText(".ipynb", notebook(cells));
    const auto p = props(doc);
    CHECK(p.lines == 20500);
    CHECK(detailOrEmpty(p, L"Cells") == L"20,500 (20,500 markdown)");
    const auto last = page(doc, 512, std::numeric_limits<size_t>::max());
    validate(last.bitmap, 512);
    CHECK(last.first + last.visible == last.total);
}

// ---- hostile and large input -----------------------------------------------------------------------------------
EVE_TEST(structured_notebook_hostile_text) {
    std::string longLine(1'500'000, 'x');
    std::string manyLines;
    for (int i = 0; i < 60000; ++i) manyLines += std::format("line {}\n", i);
    const auto text = notebook({
        codeCell(std::string("a = 'x\xE2\x80\xAEgnp.exe' # bidi override\x01\x02\n") + longLine, streamOutput("stdout", manyLines) + "," + streamOutput("stderr", longLine), 1),
        markdownCell(std::string("# ") + longLine + "\n\n* " + longLine + "\n\n> " + longLine + "\n\n| a | b |\n|---|---|\n| " + longLine + " | 2 |"),
        markdownCell("<script>alert(1)</script><img src=x onerror=alert(1)> [a](javascript:alert(1)) ![b](http://example.org/x.png)"),
        codeCell("", errorOutput("E", std::string(5000, 'e'), std::vector<std::string>(400, std::string(3000, 'z'))), 2),
        markdownCell(std::string(3000, '*') + "bold" + std::string(3000, '*') + std::string(2000, '[') + std::string(2000, '`'))});
    auto doc = openEnglishText(".ipynb", text);
    const auto start = std::chrono::steady_clock::now();
    const auto first = page(doc, 512);
    validate(first.bitmap, 512);
    const auto last = page(doc, 512, std::numeric_limits<size_t>::max());
    validate(last.bitmap, 512);
    validate(thumb(doc, 128), 128);
    (void)props(doc);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
    CHECK(first.total > first.visible);
    CHECK(first.total < 150000 + 10);   // the row budget holds
}

EVE_TEST(structured_notebook_big_image_payload) {
    // Noise does not compress: over 10 MB of base64 in one output, plus a small picture that must still work.
    const UINT w = 1900, h = 1400;
    auto noise = dib(w, h);
    std::mt19937 rng(11);
    for (size_t i = 0; i < size_t(w) * h; ++i) {
        const auto v = rng();
        noise.bits[4 * i + 0] = static_cast<BYTE>(v);
        noise.bits[4 * i + 1] = static_cast<BYTE>(v >> 8);
        noise.bits[4 * i + 2] = static_cast<BYTE>(v >> 16);
        noise.bits[4 * i + 3] = 255;
    }
    const auto big = pngBytes(noise);
    CHECK(big.size() > 7'000'000);
    const auto text = notebook({markdownCell("# Big"), codeCell("big()", displayOutput(png(big)), 1),
                                codeCell("small()", displayOutput(png(solidPng(40, 40, kGreen))), 2)});
    CHECK(text.size() > 10'000'000);
    auto doc = openEnglishText(".ipynb", text);
    const auto start = std::chrono::steady_clock::now();
    const auto p = props(doc);
    CHECK(detailOrEmpty(p, L"Images") == L"2");
    const auto card = thumb(doc, 256);   // the first picture: the noise, scaled down
    validate(card, 256);
    CHECK(card.width == 256 && card.height >= 187 && card.height <= 190);
    CHECK(colors(card, 100) > 90);
    const auto preview = page(doc, 512);
    validate(preview.bitmap, 512);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(20));
    // The same model serves any later render without decoding the payload again for the layout.
    const auto again = page(doc, 512, 3);
    validate(again.bitmap, 512);
}

EVE_TEST(structured_notebook_size_limits) {
    // 1 GB declared: refused from the declared length, nothing is read beyond the probe window.
    const std::string start = R"({"nbformat":4,"cells":[)";
    auto huge = std::make_shared<Declared>(1ull << 30, start);
    auto opened = openStream(".ipynb", huge);
    CHECK(opened);
    const auto refused = opened->handler->read_properties(*opened);
    CHECK(!refused);
    CHECK(refused.error().message == "Format size limit exceeded");
    CHECK(huge->requested <= 65536);

    // Just over the limit of 64 MiB, and a declared length the reader lies about.
    auto over = std::make_shared<Declared>(64ull * 1024 * 1024 + 1, start);
    auto overDoc = take(openStream(".ipynb", over));
    CHECK(!overDoc.handler->read_properties(overDoc));
    CHECK(!overDoc.handler->render_thumbnail(overDoc, 64));
    CHECK(over->requested <= 65536);

    // 60 MiB of real notebook served on demand: one cell with an enormous (skipped) stream output.
    const std::string head = R"J({"nbformat":4,"nbformat_minor":5,"metadata":{},"cells":[{"cell_type":"code","source":"print(1)","execution_count":1,"outputs":[{"output_type":"stream","name":"stdout","text":")J";
    auto stream = std::make_shared<RecordStream>();
    stream->head = head;
    stream->tail = R"J("}]},{"cell_type":"markdown","source":"# After the big output"}]})J";
    stream->recordSize = 1 << 16;
    stream->count = 60ull * 16;
    const auto line = std::string(stream->recordSize, 'q');
    stream->record = [&](uint64_t) { return line; };
    auto doc = take(openStream(".ipynb", stream));
    doc.language = take(Language::parse("en"));
    const auto p = props(doc);
    CHECK(p.lines == 2);
    CHECK(detailOrEmpty(p, L"First heading") == L"After the big output");
    validate(page(doc, 384).bitmap, 384);
}

EVE_TEST(structured_notebook_deep_nesting_is_refused) {
    const auto text = R"({"nbformat":4,"cells":[],"metadata":{"deep":)" + std::string(10000, '[') + std::string(10000, ']') + "}}";
    auto doc = openEnglishText(".ipynb", text);
    const auto refused = doc.handler->read_properties(doc);
    CHECK(!refused);
    CHECK(refused.error().message == "JSON document is nested too deeply");
    CHECK(!doc.handler->render_thumbnail(doc, 128));
    CHECK(!doc.handler->render_preview(doc, 128));
    // Objects nested inside a cell are as harmless.
    std::string objects, ends;
    for (int i = 0; i < 9000; ++i) {
        objects += "{\"a\":";
        ends += "}";
    }
    auto nested = openEnglishText(".ipynb", R"({"nbformat":4,"cells":[{"cell_type":"code","source":"x","outputs":[],"metadata":)" + objects + "1" + ends + "}]}");
    CHECK(!nested.handler->read_properties(nested));
}

// ---- probes and invalid input ----------------------------------------------------------------------------------
EVE_TEST(structured_notebook_probe) {
    const auto& handler = structuredDoc();
    const auto accepts = [&](std::string_view text, std::string ext = ".ipynb") { return handler.probe(ext, bytes(text)); };
    CHECK(accepts(R"({"nbformat":4,"cells":[]})"));
    CHECK(accepts("\xEF\xBB\xBF  \n{\"metadata\":{},\"nbformat\":4}"));
    CHECK(accepts(R"({"cells":[],"metadata":{"a":{"nbformat":1}},"nbformat":3})"));
    CHECK(!accepts(R"({"cells":[],"metadata":{}})"));            // whole file, no nbformat
    CHECK(!accepts(R"({"log":{"version":"1.2","entries":[]}})"));
    CHECK(!accepts(R"(["nbformat"])"));
    CHECK(!accepts(R"({"nbformat":"four"})"));
    CHECK(!accepts("nbformat: 4"));
    CHECK(!accepts(""));
    CHECK(!accepts("<?xml version=\"1.0\"?><gpx/>"));
    CHECK(!accepts(R"({"nbformat":4})", ".txt"));
    // A long notebook writes nbformat last: beyond the 64 KiB the registry shows the probe. A cell gives it away.
    std::string prefix = R"({"cells":[{"cell_type":"code","source":")" + std::string(70000, 'x');
    CHECK(accepts(prefix));
    CHECK(!accepts(R"({"items":[{"source":")" + std::string(70000, 'x')));
    // Through the registry.
    CHECK(!HandlerRegistry{}.open(".ipynb", take(IByteStream::fromMemory(bytes(R"({"log":{"entries":[]}})")))));
    CHECK(HandlerRegistry{}.open(".ipynb", take(IByteStream::fromMemory(bytes(R"({"nbformat":4,"cells":[]})")))));
}

EVE_TEST(structured_notebook_invalid_documents_fail_gracefully) {
    const auto failsWith = [](std::string_view text, std::string_view message) {
        auto doc = openEnglishText(".ipynb", text);
        for (int kind = 0; kind < 3; ++kind) {
            const auto error = kind == 0   ? doc.handler->read_properties(doc).error_or(ExtError{})
                               : kind == 1 ? doc.handler->render_thumbnail(doc, 96).error_or(ExtError{})
                                           : doc.handler->render_preview(doc, 96).error_or(ExtError{});
            CHECK(error.message == message);
        }
    };
    failsWith(R"({"nbformat":4,"cells":[{"cell_type":"code")", "Invalid JSON document");          // truncated
    failsWith(R"({"nbformat":4,"cells":[{"cell_type":"code",}]})", "Invalid JSON document");       // trailing comma
    failsWith(R"({"nbformat":4,"cells":[]} trailing)", "Invalid JSON document");
    failsWith(R"({"nbformat":4})", "Not a Jupyter notebook");                                      // no cells
    failsWith(R"({"nbformat":4,"cells":"none"})", "Not a Jupyter notebook");
    // Odd but valid content keeps working.
    auto odd = openEnglishText(".ipynb", R"({"nbformat":4,"cells":[1,null,"x",{"cell_type":"code"},{"cell_type":"markdown","source":7},)"
                                         R"({"cell_type":"code","source":[1,2],"outputs":[5,{"output_type":"stream","text":3},{"output_type":"error"},)"
                                         R"({"output_type":"display_data","data":{"image/png":12}}]},{"cell_type":"mystery"}]})");
    const auto p = props(odd);
    CHECK(p.lines == 3);   // the three objects with a known cell_type
    validate(page(odd, 256).bitmap, 256);
    validate(thumb(odd, 256), 256);
}

EVE_TEST(structured_notebook_fuzz) {
    const auto rich = richNotebook();
    fuzz(".ipynb", bytes(rich), 96);
    fuzz(".ipynb", bytes(legacyNotebook()), 64, 19);
    fuzz(".ipynb", bytes(notebook({markdownCell("# t\n- a\n- b\n\n```python\nx = 1\n```\n> q\n\n| a | b |\n|---|---|\n| 1 | 2 |"), codeCell("x", "", 1)})), 64, 23);
}

// ---- JSON reader -----------------------------------------------------------------------------------------------
EVE_TEST(structured_json_reader) {
    namespace js = sx::json;
    CHECK(js::validate(R"({"a":[1,2.5e-3,-0,true,false,null,"x\u00e9\n",{"b":{}}]})").valid);
    CHECK(js::validate("\xEF\xBB\xBF [1]").valid);
    CHECK(js::validate(R"({"n":NaN,"i":-Infinity,"tab":"a	b"})").valid);   // lenient like Python's json module
    CHECK(!js::validate("").valid);
    CHECK(!js::validate("{").valid);
    CHECK(!js::validate(R"({"a":1,})").valid);
    CHECK(!js::validate(R"([1 2])").valid);
    CHECK(!js::validate(R"({"a" 1})").valid);
    CHECK(!js::validate(R"({a:1})").valid);
    CHECK(!js::validate(R"("unterminated)").valid);
    CHECK(!js::validate(R"([1] [2])").valid);
    CHECK(!js::validate(R"("bad \q escape")").valid);

    const auto shallow = js::validate(std::string(200, '[') + std::string(200, ']'));
    CHECK(!shallow.valid && shallow.tooDeep);
    const auto within = js::validate(std::string(100, '[') + std::string(100, ']'));
    CHECK(within.valid && !within.tooDeep && within.depth == 100);
    const auto deep = js::validate(std::string(1'000'000, '[') + std::string(1'000'000, ']'));
    CHECK(deep.tooDeep);   // iterative: a million levels do not overflow the stack

    const std::string text = R"({"name":"caf\u00e9 \ud83d\ude00","list":[10,20,{"k":"v"}],"n":-1.5e2,"flag":true,"nil":null,"esc":"a\/b\"c\\d"})";
    const auto parsed = js::parse(text);
    CHECK(parsed.status.valid);
    const auto root = parsed.root;
    CHECK(root.isObject() && root.count() == 6);
    CHECK(root.member("name").string() == "caf\xC3\xA9 \xF0\x9F\x98\x80");
    CHECK(root.member("list").isArray() && root.member("list").count() == 3);
    CHECK(root.member("n").number().value() == -150.0);
    CHECK(root.member("flag").isTrue());
    CHECK(root.member("nil").type() == js::Type::null);
    CHECK(!root.member("missing"));
    CHECK(root.member("esc").string() == "a/b\"c\\d");
    CHECK(root.member("name").string(4) == "caf");   // limit in bytes, never inside a sequence
    std::vector<double> values;
    root.member("list").elements([&](js::Value v) {
        if (const auto n = v.number()) values.push_back(*n);
    });
    CHECK((values == std::vector<double>{10, 20}));
    size_t seen = 0;
    root.members([&](std::string_view, js::Value) { return ++seen < 3; });
    CHECK(seen == 3);   // returning false stops the walk

    CHECK(js::unescape(R"(\ud800x)") == "\xEF\xBF\xBDx");   // lone surrogates become U+FFFD
    CHECK(js::unescape(R"(\u0041\u00e9\u20ac)") == "A\xC3\xA9\xE2\x82\xAC");
    CHECK(js::unescape(std::string(100, 'a'), 10).size() == 10);
    CHECK(js::parse("  [1, 2]  ").root.count() == 2);
    CHECK(js::Value{}.type() == js::Type::invalid);
}

// ---- text helpers ----------------------------------------------------------------------------------------------
EVE_TEST(structured_text_helpers) {
    CHECK(sx::stripAnsi("\x1b[0;31mred\x1b[0m plain \x1b[38;5;241mgrey\x1b[39m") == "red plain grey");
    CHECK(sx::stripAnsi("a\x1b]0;window title\x07" "b\x1b]8;;http://x\x1b\\link\x1b]8;;\x1b\\") == "ablink");
    CHECK(sx::stripAnsi("progress\b\b\bdone\x07") == "progressdone");
    CHECK(sx::stripAnsi("trailing escape \x1b") == "trailing escape ");
    CHECK(sx::stripAnsi("\x1b[") == "");
    CHECK(sx::stripAnsi("\xC3\xA9t\xC3\xA9") == "\xC3\xA9t\xC3\xA9");

    CHECK(sx::htmlToText("<div><p>Hello <b>big</b>&nbsp;world</p><ul><li>a</li><li>b</li></ul></div>", 1000) == "Hello big world\na\nb");
    CHECK(sx::htmlToText("<table><tr><th>x</th><th>y</th></tr><tr><td>1</td><td>2</td></tr></table>", 1000) == "x\ty\n1\t2");
    CHECK(sx::htmlToText("<style>p{color:red}</style><script>alert('x')</script>text &lt;&amp;&gt; &#65;&#x42; &unknown;", 1000) == "text <&> AB &unknown;");
    CHECK(sx::htmlToText("a<!-- hidden -->b <3 c", 1000) == "ab <3 c");
    CHECK(sx::htmlToText(std::string(5000, 'x'), 100).size() <= 100);

    CHECK(sx::tidy(L"a\u202Eb\u200Bc\x01" L"d\te") == L"a?b?c?d e");
    CHECK(sx::tidyUtf8("caf\xC3\xA9", 10) == L"caf\u00e9");
    CHECK(sx::tidyUtf8(std::string(5000, 'a'), 10) == L"aaaaaaaaa\u2026");
    CHECK(sx::clip(L"\U0001F600\U0001F600\U0001F600", 2) == L"\u2026");   // a surrogate pair is never split
    const auto lines = sx::splitLines("a\r\nb\rc\n\nd\n", 100);
    CHECK((lines == std::vector<std::string_view>{"a", "c", "", "d"}));   // a bare \r rewrites the line, like a terminal
    CHECK(sx::splitLines("1\n2\n3\n4", 2).size() == 2);

    CHECK(sx::parseIso8601("1970-01-01T00:00:00Z") == 0.0);
    CHECK(sx::parseIso8601("2024-05-01T12:34:56.5+02:00") == 1714559696.5);
    CHECK(sx::parseIso8601("2024-05-01 12:34:56") == 1714566896.0);
    CHECK(sx::parseIso8601("2024-05-01") == 1714521600.0);
    CHECK(sx::parseIso8601("2024-02-29T00:00:00-0130") == 1709164800.0 + 5400);
    CHECK(!sx::parseIso8601("yesterday"));
    CHECK(!sx::parseIso8601("2024-13-01T00:00:00Z"));
    CHECK(!sx::parseIso8601("2024-05-01T25:00:00Z"));
    CHECK(!sx::parseIso8601("2024-05-01T12:00:00Zjunk"));
    CHECK(!sx::parseIso8601(""));

    const auto en = english();
    const auto fr = take(Language::parse("fr"));
    CHECK(sx::countText(1234567, en) == L"1,234,567");
    CHECK(sx::countText(1234567, fr) == L"1\u00a0234\u00a0567");
    CHECK(sx::countText(12, en) == L"12");
    CHECK(sx::decimal(3.14159, 2, en) == L"3.14");
    CHECK(sx::decimal(3.14159, 2, fr) == L"3,14");
    CHECK(sx::distanceText(950, en) == L"950.0 m");
    CHECK(sx::distanceText(12345, en) == L"12.35 km");
    CHECK(sx::distanceText(12345, fr) == L"12,35 km");
    CHECK(sx::durationText(45, en) == L"45 s");
    CHECK(sx::durationText(3725, en) == L"1 h 2 min 5 s");
    CHECK(sx::durationText(200000, en) == L"2 d 7 h 33 min");
    CHECK(sx::millisText(250, en) == L"250 ms");
    CHECK(sx::millisText(2500, en) == L"2.50 s");
}

// ---- markdown layout -------------------------------------------------------------------------------------------
EVE_TEST(structured_markdown_blocks) {
    using sx::flow::Kind;
    Flow f;
    sx::flow::Builder b(f.layout, english(), ".py");
    b.markdown("# Title\n\nFirst paragraph\ncontinues here.\n\n- one\n- two\n  - nested\n\n1. first\n2. second\n\n> quoted\n\n---\n\n"
               "```python\nprint('x')\n```\n\n| a | b |\n|---|---|\n| 1 | 2 |\n\nSetext\n======\n\n- [ ] todo\n- [x] done");
    // The level-one heading takes two rows (it is drawn larger), with its underline on the last one.
    CHECK(f.count(Kind::heading) == 4);   // Title x2, Setext x2
    const auto headings = f.texts(Kind::heading);
    CHECK(headings[0] == L"Title" && headings[1] == L"Title");
    CHECK(f.layout.rows[0].kind == Kind::heading && f.layout.rows[0].number == 1 && f.layout.rows[1].flags & sx::flow::fUnderline);
    const auto prose = f.texts(Kind::prose);
    CHECK(std::ranges::find(prose, L"First paragraph continues here.") != prose.end());   // soft breaks join
    CHECK(std::ranges::find(prose, L"one") != prose.end());
    CHECK(std::ranges::find(prose, L"nested") != prose.end());
    CHECK(std::ranges::find(prose, L"quoted") != prose.end());
    CHECK(std::ranges::find(prose, L"\u2610 todo") != prose.end());
    CHECK(std::ranges::find(prose, L"\u2611 done") != prose.end());
    CHECK(std::ranges::find(prose, L"a  \u2502  b") != prose.end());   // table rows are joined
    CHECK(std::ranges::find(prose, L"1  \u2502  2") != prose.end());
    CHECK(f.count(Kind::rule) == 1);
    CHECK(f.texts(Kind::fence) == std::vector<std::wstring>{L"print('x')"});
    size_t numbered = 0, bullets = 0, quotes = 0;
    for (const auto& row : f.layout.rows) {
        if (row.kind != Kind::prose) continue;
        numbered += row.marker == sx::flow::Marker::list && row.number > 0;
        bullets += row.marker == sx::flow::Marker::list && row.number == 0;
        quotes += (row.flags & sx::flow::fQuote) != 0;
    }
    CHECK(numbered == 2 && bullets == 5 && quotes == 1);
    // Nested items are indented deeper than their parent.
    const auto indentOf = [&](std::wstring_view text) {
        for (const auto& row : f.layout.rows)
            if (row.kind == Kind::prose && rowText(f.layout, row) == text) return row.indent;
        return uint8_t{255};
    };
    CHECK(indentOf(L"nested") > indentOf(L"one"));
}

EVE_TEST(structured_markdown_inline_styles) {
    using sx::RunStyle;
    const auto style = [](std::wstring_view in) {
        std::wstring out;
        std::vector<sx::Run> runs;
        sx::flow::inlineStyle(in, out, runs);
        return std::make_pair(out, runs);
    };
    const auto [text, runs] = style(L"**bold** and *it* and `code` and [link](http://x.org) ~~gone~~ <b>tag</b> snake_case_word 2 * 3 * 4");
    CHECK(text == L"bold and it and code and link gone tag snake_case_word 2 * 3 * 4");
    const auto covers = [&](std::wstring_view word, uint8_t flag) {
        const auto at = text.find(word);
        for (const auto& r : runs)
            if (r.start <= at && at + word.size() <= r.start + r.length && (r.style & flag)) return true;
        return false;
    };
    CHECK(covers(L"bold", RunStyle::bold));
    CHECK(covers(L"it", RunStyle::italic));
    CHECK(covers(L"code", RunStyle::code));
    CHECK(covers(L"link", RunStyle::link));
    CHECK(covers(L"gone", RunStyle::strike));
    CHECK(!covers(L"tag", RunStyle::bold));
    CHECK(style(L"![logo](a.png) and <br> and <https://example.org/x>").first == L"[logo] and   and https://example.org/x");
    CHECK(style(L"\\*not italic\\* a*b").first == L"*not italic* a*b");
    CHECK(style(L"*unclosed and **also unclosed").first == L"*unclosed and **also unclosed");
    CHECK(style(L"<span style=\"x\">kept</span> <notatag> 1 < 2").first == L"kept <notatag> 1 < 2");
    CHECK(style(L"[**bold link**](u)").second.size() >= 1);
    CHECK(style(L"``a ` b``").first == L"a ` b");
    CHECK(style(std::wstring(5000, L'*')).first.size() == 5000);
}

EVE_TEST(structured_markdown_code_fences_are_coloured) {
    using sx::flow::Kind;
    Flow f;
    sx::flow::Builder b(f.layout, english(), ".py");
    b.markdown("```python\ndef f(x):\n    return 'a' + str(x)  # c\n```");
    b.code("import os\nx = 1", 3);
    CHECK(f.count(Kind::fence) == 2 && f.count(Kind::code) == 2);
    size_t spans = 0;
    for (const auto& line : f.layout.lines) spans += line.spanCount;
    CHECK(spans >= 8);   // the lexer coloured keywords, strings and comments
    const auto& first = f.layout.rows[2];
    CHECK(first.kind == Kind::code && first.marker == sx::flow::Marker::in && first.number == 3);
    CHECK(f.layout.rows[3].marker == sx::flow::Marker::none);
}

EVE_TEST(structured_flow_builder_limits) {
    using sx::flow::Kind;
    Flow f;
    sx::flow::Builder b(f.layout, english(), ".py");
    std::string source;
    for (int i = 0; i < 5000; ++i) source += "x = 1\n";
    b.code(source, 1);
    CHECK(f.count(Kind::code) == sx::flow::kCodeLines);
    CHECK(f.texts(Kind::note).size() == 1);
    CHECK(f.texts(Kind::note)[0] == L"\u2026 3500 more items");
    b.lines(std::string(200000, 'y'), Kind::out, sx::flow::Marker::out, 5, 10);
    CHECK(rowText(f.layout, f.layout.rows.back()).size() <= 400);   // a huge line is cut
    std::string more;
    for (int i = 0; i < 400000; ++i) more += "a\n";
    const auto before = f.layout.rows.size();
    b.lines(more, Kind::out, sx::flow::Marker::none, -1, 1'000'000);
    CHECK(f.layout.rows.size() - before <= 400000 + 1);
    for (int i = 0; i < 6; ++i) b.lines(more, Kind::out, sx::flow::Marker::none, -1, 1'000'000);
    CHECK(f.layout.rows.size() <= sx::flow::kMaxRows);
    CHECK(b.full());
    // The geometry of any preview size leaves room for rows.
    for (const UINT side : {16u, 64u, 512u, 2048u}) {
        sx::flow::Layout layout;
        sx::flow::geometry(layout, side);
        CHECK(layout.capacity >= 1 && layout.width >= 40);
    }
}
}
