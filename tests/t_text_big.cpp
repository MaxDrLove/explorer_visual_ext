#include "harness.h"
#include "t_text_cpu.h"
#include "txt_doc.h"
#include "txt_page.h"
#include <atomic>
using namespace eve;
using namespace tests;

// CodeTextHandler on big inputs: the 2 MiB prefix rule, scrolling pages, lexer state across checkpoints and timing.
namespace {
using syntax::Kind;

// A file that only exists as a rule: 64-byte C lines made on demand, so a 50 MB "file" costs nothing until it is read.
class Generated final : public IByteStream {
    uint64_t size_;
public:
    static constexpr size_t unit = 64;
    mutable std::atomic<uint64_t> requested{0}, highest{0};
    mutable std::atomic<size_t> reads{0};
    explicit Generated(uint64_t size) : size_(size) {}
    uint64_t size() const override { return size_; }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        if (offset > size_ || length > size_ - offset) return fail("Read outside the stream", E_INVALIDARG);
        ++reads;
        requested += length;
        highest = std::max<uint64_t>(highest.load(), offset + length);
        Buffer out(length);
        for (size_t i = 0; i < length;) {
            const uint64_t at = offset + i, row = at / unit;
            const auto text = std::format("int v{:08} = {};", row, row % 1000);
            for (size_t column = static_cast<size_t>(at % unit); column < unit && i < length; ++column, ++i) {
                const char c = column == unit - 1 ? '\n' : column < text.size() ? text[column] : ' ';
                out[i] = static_cast<std::byte>(c);
            }
        }
        return out;
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};

Document virtualDoc(const std::shared_ptr<Generated>& stream, std::string_view language = "en") {
    auto doc = take(HandlerRegistry{}.open(".c", stream));
    doc.language = take(Language::parse(language));
    return doc;
}
PreviewPage pageOf(const Document& doc, size_t first, UINT side = 400) {
    return take(doc.handler->render_preview_page(doc, side, first));
}
bool same(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height &&
           std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}
std::shared_ptr<const txt::Model> modelOf(const Document& doc) { return take(txt::load(doc, true)); }

std::string numbered(size_t rows) {
    std::string text;
    for (size_t i = 1; i <= rows; ++i) text += std::format("int value_{} = {}; // row {}\n", i, i * 7, i);
    return text;
}
std::string bigSource(size_t bytes) {
    std::string text;
    text.reserve(bytes + 128);
    for (size_t i = 0; text.size() < bytes; ++i) {
        if (i % 97 == 0) text += "/* block comment that\n   spans three lines\n   of text */\n";
        text += std::format("    for (int i = {}; i < n; ++i) {{ sum += data[i] * 31; }} // loop\n", i);
    }
    return text;
}
std::string repeated(std::string_view unit, size_t lines) {
    std::string text;
    for (size_t count = 0; count < lines; count += static_cast<size_t>(std::ranges::count(unit, '\n'))) text += unit;
    return text;
}

std::vector<syntax::Span> lexedAt(const txt::Model& model, size_t line) {
    auto lexer = model.lexerBefore(line);
    std::vector<syntax::Span> spans;
    lexer.line(model.line(line), model.line(line + 1), spans);
    return spans;
}
Kind kindAt(const std::vector<syntax::Span>& spans, size_t at) {
    for (const auto& span : spans)
        if (span.start <= at && at < span.start + span.length) return span.kind;
    return Kind::plain;
}
bool wholly(const std::vector<syntax::Span>& spans, size_t length, Kind kind) {
    for (size_t i = 0; i < length; ++i)
        if (kindAt(spans, i) != kind) return false;
    return length > 0;
}
bool equal(const std::vector<syntax::Span>& a, const std::vector<syntax::Span>& b) {
    return std::ranges::equal(a, b, [](const syntax::Span& x, const syntax::Span& y) {
        return x.start == y.start && x.length == y.length && x.kind == y.kind;
    });
}
}

EVE_TEST(text_big_file_reads_only_the_first_2_mib) {
    const auto stream = std::make_shared<Generated>(50 * MiB);
    auto doc = virtualDoc(stream);
    CHECK(stream->requested.load() == 65536 && stream->reads.load() == 1);   // open() only screens 64 KiB
    validate(take(doc.handler->render_thumbnail(doc, 128)), 128);
    CHECK(stream->requested.load() == 65536);   // a thumbnail is the first screenful: no further read

    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.lines == 2 * MiB / Generated::unit);
    CHECK(stream->requested.load() <= 2 * MiB + 100 * 1024);
    const auto loaded = stream->requested.load(), calls = stream->reads.load();

    const auto top = pageOf(doc, 0);
    CHECK(top.total == 2 * MiB / Generated::unit && top.visible < top.total && top.first == 0);
    const auto middle = pageOf(doc, 16000);
    CHECK(middle.first == 16000 && !same(top.bitmap, middle.bitmap));
    const auto tail = pageOf(doc, 1'000'000'000);
    CHECK(tail.first == top.total - tail.visible);
    validate(take(doc.handler->render_preview(doc, 300)), 300);
    CHECK(stream->requested.load() == loaded && stream->reads.load() == calls);   // scrolling never reads again
    CHECK(stream->highest.load() <= 2 * MiB);
}

EVE_TEST(text_truncation_starts_above_2_mib) {
    for (const uint64_t size : {2 * MiB - 1, 2 * MiB, 2 * MiB + 1}) {
        const auto stream = std::make_shared<Generated>(size);
        auto doc = virtualDoc(stream);
        const auto properties = take(doc.handler->read_properties(doc));
        const bool truncated = size > 2 * MiB;
        CHECK(properties.lines == 2 * MiB / Generated::unit);
        CHECK(properties.comment.contains(L"First 2 MiB shown") == truncated);
        CHECK(std::ranges::any_of(properties.details, [](const auto& d) { return d.first == L"Note"; }) == truncated);
        CHECK(stream->requested.load() == std::min<uint64_t>(size, 2 * MiB));
        // The banner strip is drawn in the top-right corner of a truncated preview only.
        const auto page = pageOf(doc, 0, 256);
        const auto tiny = std::make_shared<Generated>(4096);
        auto plain = virtualDoc(tiny);
        const auto reference = pageOf(plain, 0, 256);
        const auto corner = pixel(page.bitmap, 253, 2), background = pixel(reference.bitmap, 253, 2);
        CHECK((corner != background) == truncated);
    }
}

EVE_TEST(text_truncation_note_is_shown_in_french) {
    const auto stream = std::make_shared<Generated>(50 * MiB);
    const auto doc = virtualDoc(stream, "fr");
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.comment == L"32768 lignes | UTF-8 | 2 premiers Mio affichés");
    CHECK(std::ranges::any_of(properties.details, [](const auto& d) {
        return d.first == L"Remarque" && d.second == L"2 premiers Mio affichés";
    }));
}

EVE_TEST(text_prefix_never_splits_a_character) {
    Buffer euro(3 * MiB);
    for (size_t i = 0; i < euro.size(); ++i) euro[i] = static_cast<std::byte>("\xe2\x82\xac"[i % 3] & 0xff);
    const auto doc = openEnglish(".c", euro);
    const auto model = modelOf(doc);
    CHECK(model->truncated && model->encoding == L"UTF-8");
    CHECK(model->text.size() == 2 * MiB / 3);   // the 2 bytes of a cut euro sign are dropped, not decoded as U+FFFD
    CHECK(std::ranges::all_of(model->text, [](wchar_t c) { return c == L'\u20ac'; }));
    validate(take(doc.handler->render_preview(doc, 200)), 200);

    // UTF-16: the prefix ends between the two halves of a surrogate pair.
    Buffer wide{std::byte{0xff}, std::byte{0xfe}};
    const auto unit = [&](unsigned value) {
        wide.push_back(static_cast<std::byte>(value & 255));
        wide.push_back(static_cast<std::byte>(value >> 8));
    };
    for (size_t i = 0; i < 2 * MiB / 2 - 2; ++i) unit('a');
    unit(0xd83d);
    unit(0xde00);
    for (size_t i = 0; i < 1000; ++i) unit('b');
    const auto utf16 = openEnglish(".c", wide);
    const auto decoded = modelOf(utf16);
    CHECK(decoded->encoding == L"UTF-16LE" && decoded->truncated);
    CHECK(decoded->text.size() == 2 * MiB / 2 - 2 && std::ranges::all_of(decoded->text, [](wchar_t c) { return c == L'a'; }));
}

EVE_TEST(text_scrolling_pages) {
    const auto source = numbered(1000);
    const auto doc = openEnglish(".c", bytes(source));
    const auto top = pageOf(doc, 0);
    CHECK(top.first == 0 && top.total == 1000 && top.visible > 5 && top.visible < top.total);
    const auto middle = pageOf(doc, 500);
    CHECK(middle.first == 500 && middle.visible == top.visible && middle.total == 1000);
    CHECK(!same(top.bitmap, middle.bitmap));
    for (size_t a = 0; a < 5; ++a)
        for (size_t b = a + 1; b < 6; ++b)
            CHECK(!same(pageOf(doc, a).bitmap, pageOf(doc, b).bitmap));   // every notch changes the picture

    const auto tail = pageOf(doc, 999'999), exact = pageOf(doc, 1000 - top.visible);
    CHECK(tail.first == 1000 - top.visible && tail.visible == top.visible && tail.total == 1000);
    CHECK(same(tail.bitmap, exact.bitmap));
    CHECK(same(take(doc.handler->render_preview(doc, 400)), top.bitmap));   // render_preview is page 0
    const auto viaThumbnail = take(doc.handler->render_thumbnail(doc, 400));
    CHECK(!same(viaThumbnail, top.bitmap));   // thumbnails keep their own compact layout
    validate(viaThumbnail, 400);
}

EVE_TEST(text_short_files_do_not_scroll) {
    const auto capacity = pageOf(openEnglish(".c", bytes(numbered(1000))), 0).visible;
    const auto fitting = numbered(capacity), oneMore = numbered(capacity + 1);
    const auto doc = openEnglish(".c", bytes(fitting));
    const auto whole = pageOf(doc, 5);
    CHECK(whole.first == 0 && whole.visible == capacity && whole.total == 0);
    const auto longer = pageOf(openEnglish(".c", bytes(oneMore)), 0);
    CHECK(longer.visible == capacity && longer.total == capacity + 1);
    const auto last = pageOf(openEnglish(".c", bytes(oneMore)), 99);
    CHECK(last.first == 1 && last.visible == capacity);

    const auto tiny = pageOf(openEnglish(".py", bytes("print(1)\nprint(2)\n")), 7);
    CHECK(tiny.first == 0 && tiny.visible == 2 && tiny.total == 0);
    const auto single = pageOf(openEnglish(".py", bytes("print(1)")), 0);
    CHECK(single.visible == 1 && single.total == 0);
}

EVE_TEST(text_page_does_not_depend_on_the_render_order) {
    std::string source;
    for (size_t i = 0; i < 1500; ++i)
        source += i % 200 == 3 ? "/* a comment\n   over three\n   lines */\n" : std::format("int v{} = {};\n", i, i);
    const auto model = modelOf(openEnglish(".c", bytes(source)));
    CHECK(model->lines.size() > 1500);

    const auto fresh = openEnglish(".c", bytes(source));
    const auto expected = pageOf(fresh, 700);
    const auto forward = openEnglish(".c", bytes(source));
    for (const size_t first : std::initializer_list<size_t>{0, 37, 256, 511, 1200}) pageOf(forward, first);
    CHECK(same(pageOf(forward, 700).bitmap, expected.bitmap));
    const auto backward = openEnglish(".c", bytes(source));
    for (const size_t first : std::initializer_list<size_t>{1400, 900, 300, 255, 0}) pageOf(backward, first);
    CHECK(same(pageOf(backward, 700).bitmap, expected.bitmap));
}

EVE_TEST(text_csv_grid_scrolls_by_row_with_a_sticky_header) {
    std::string csv = "id,name,score\n";
    for (int i = 1; i <= 500; ++i) csv += std::format("{},name{},{}\n", i, i, i * 3 % 101);
    const auto doc = openEnglish(".csv", bytes(csv));
    const auto top = pageOf(doc, 0), later = pageOf(doc, 200);
    CHECK(top.first == 0 && top.total == 501 && top.visible < top.total);
    CHECK(later.first == 200 && later.total == 501 && later.visible == top.visible);
    CHECK(!same(top.bitmap, later.bitmap));
    // The header row keeps its place and look while the data rows below it change.
    const size_t rowBytes = size_t(top.bitmap.width) * 4;
    for (UINT y = 6; y < 17; ++y)
        CHECK(std::memcmp(top.bitmap.bits + y * rowBytes, later.bitmap.bits + y * rowBytes, rowBytes) == 0);
    bool differs = false;
    for (UINT y = 24; y < 200; ++y)
        differs |= std::memcmp(top.bitmap.bits + y * rowBytes, later.bitmap.bits + y * rowBytes, rowBytes) != 0;
    CHECK(differs);
    CHECK(same(pageOf(doc, 1).bitmap, top.bitmap));   // row 0 is the header, so row 1 is where the data starts
    const auto tail = pageOf(doc, 1'000'000);
    CHECK(tail.first + tail.visible == 501 && tail.total == 501);

    std::string tsv = "a\tb\n";
    for (int i = 0; i < 300; ++i) tsv += std::format("{}\tx{}\n", i, i);
    const auto table = pageOf(openEnglish(".tsv", bytes(tsv)), 100);
    CHECK(table.first == 100 && table.total == 301);
}

EVE_TEST(text_block_comment_is_kept_across_checkpoints) {
    std::string source = "int before = 1;\n/*\n";
    for (int i = 0; i < 3000; ++i) source += std::format(" * comment line {}\n", i);
    source += " */\nint after = 2;\n";
    const auto doc = openEnglish(".c", bytes(source));
    const auto model = modelOf(doc);
    CHECK(model->lines.size() == 3004);
    for (const size_t line : {2u, 255u, 256u, 257u, 511u, 512u, 1500u, 2999u, 3001u})
        CHECK(wholly(lexedAt(*model, line), model->line(line).size(), Kind::comment));
    CHECK(kindAt(lexedAt(*model, 3003), 0) != Kind::comment && kindAt(lexedAt(*model, 3003), 0) != Kind::plain);

    // The same text with the comment never opened: every visible line in the middle is coloured differently.
    auto closed = source;
    closed.replace(closed.find("/*\n"), 3, "//\n");
    const auto open = pageOf(doc, 1500), line = pageOf(openEnglish(".c", bytes(closed)), 1500);
    CHECK(open.first == 1500 && !same(open.bitmap, line.bitmap));
}

EVE_TEST(text_string_and_fence_state_is_kept_across_checkpoints) {
    std::string python = "x = 1\ndoc = \"\"\"\n";
    for (int i = 0; i < 2000; ++i) python += std::format("plain words inside the docstring {}\n", i);
    python += "\"\"\"\ny = 2\n";
    const auto py = modelOf(openEnglish(".py", bytes(python)));
    for (const size_t line : {2u, 256u, 700u, 1999u})
        CHECK(wholly(lexedAt(*py, line), py->line(line).size(), Kind::string));
    CHECK(!wholly(lexedAt(*py, 2003), py->line(2003).size(), Kind::string));

    std::string markdown = "# Title\n\n```c\n";
    for (int i = 0; i < 1500; ++i) markdown += "int a = 1;\n";
    markdown += "```\n\nint a = 1;\n";
    const auto md = modelOf(openEnglish(".md", bytes(markdown)));
    for (const size_t line : {3u, 255u, 256u, 1000u, 1502u}) {
        const auto spans = lexedAt(*md, line);
        CHECK(kindAt(spans, 0) != Kind::plain && kindAt(spans, 8) == Kind::number);   // still C inside the fence
    }
    CHECK(lexedAt(*md, 1505).empty());   // after the closing fence the same text is plain prose

    std::string rust = "/* level one\n/* level two\n";
    for (int i = 0; i < 1500; ++i) rust += " text\n";
    rust += " */\n";
    for (int i = 0; i < 1500; ++i) rust += " more text\n";
    rust += " */\nfn main() {}\n";
    const auto rs = modelOf(openEnglish(".rs", bytes(rust)));
    for (const size_t line : {2u, 700u, 1503u, 1504u, 2000u, 3001u})   // still inside the outer comment
        CHECK(wholly(lexedAt(*rs, line), rs->line(line).size(), Kind::comment));
    const auto after = lexedAt(*rs, rs->lines.size() - 1);
    CHECK(kindAt(after, 0) == Kind::keyword);
    const auto c = modelOf(openEnglish(".c", bytes(rust)));   // C does not nest: the first "*/" ends the comment
    CHECK(!wholly(lexedAt(*c, 2000), c->line(2000).size(), Kind::comment));
}

EVE_TEST(text_checkpointed_lexing_equals_sequential_lexing) {
    struct Shape {
        std::string_view ext, unit;
    };
    const Shape shapes[]{
        {".c", "/* begin\n still\n end */ int x = 1; // tail\nconst char* s = \"a\";\nint y = 2;\n"},
        {".py", "x = \"\"\"start\nmiddle\nend\"\"\" + 'a'\ndef f(): pass\n# comment\n"},
        {".md", "# Title\n\n```c\nint a = 1;\n```\nSetext\n===\n"},
        {".rs", "/* a /* b\nc */ d */\nfn main() {}\nlet s = \"x\";\nlet n = 1_000u32; // c\n"},
        {".sh", "cat <<EOF\nbody $x\nEOF\necho done\n# c\n"},
        {".vue", "<template>\n<p>{{ a }}</p>\n</template>\n<script>\nlet a = 1; /* c\n d */\n</script>\n<style>\n"
                 "p { color: red; }\n/* c\n*/\n</style>\n<!-- c -->\n"},
        {".org", "* TODO Heading :tag:\n#+BEGIN_SRC python\nx = 1\n#+END_SRC\n:PROPERTIES:\n:ID: 1\n:END:\n"},
        {".adoc", "= Title\n----\ncode here\n----\nText with *bold*\n"},
        {".rst", "Title\n=====\nText\n\n.. code:: python\n\n    x = 1\n"},
        {".yaml", "key: |\n  text\n  more\nnext: 1\n# c\n"},
        {".ps1", "<# block\n comment #>\nWrite-Host \"x\"\n@\"\nhere $a\n\"@\n$v = 1\n"},
        {".ml", "(* nested (* c *)\n still *) let x = 1\nlet s = \"a\"\n"},
        {".hs", "{- block {- nested -}\n more -}\nmain = return ()\n"},
        {".lua", "--[[ block\n comment ]]\nprint(\"x\")\nlocal s = [[string\nmulti]]\n"},
        {".rb", "=begin\ncomment\n=end\nputs 1\n<<~EOS\n  body\nEOS\n"},
        {".php", "<<<EOT\nbody\nEOT;\n/* c\n*/\n"},
        {".go", "var s = `raw\n string`\nfunc f() {}\n"},
        {".js", "const t = `a\n${b}\nc`;\n/* c\n*/\n"},
        {".cs", "var s = @\"a\nb\";\nint x;\n"},
        {".xaml", "<Grid\n  Width=\"1\"\n  Height=\"2\">\n<!-- c\n d -->\n</Grid>\n<Button/>\n"},
        {".tex", "\\begin{verbatim}\nx % y\n\\end{verbatim}\n% comment\n\\section{A}\n"},
        {".toml", "a = \"\"\"\nb\n\"\"\"\nc = 1\n[t]\n"},
        {".sql", "/* c\n*/ select 1;\n-- x\n"},
        {".css", "/* c\n*/\np { color: red; }\n@media x {\n}\n"},
        {".swift", "let s = \"\"\"\nmulti\n\"\"\"\n/* c /* n */ */\nlet a = 1\n"},
        {".kt", "val s = \"\"\"\nraw\n\"\"\"\n/* c\n*/\n"},
        {".ex", "@doc \"\"\"\nDocs\n\"\"\"\ndef f, do: 1\n# c\n"},
        {".s", ".text\n/* c\n*/ mov r0, #1 @ note\n.globl main\nmain:\n"},
        {".reg", "Windows Registry Editor Version 5.00\r\n[HKEY_CURRENT_USER\\Software\\App]\r\n\"Data\"=hex:01,02,\\\r\n"
                 "  03,04,\\\r\n  05\r\n@=dword:0000002a\r\n[-HKEY_CURRENT_USER\\Software\\Old]\r\n"},
        {".ini", "; comment\n[section]\nkey = value \\\n  continued\nurl = http://x.y/z # note\n"},
        {".bat", "@echo off\nrem comment\nset A=1\nif exist x (\n  echo %A%\n)\n:label\ngoto :eof\n"},
        {".txt", "Title\n=====\n\n- bullet with https://example.com\nNOTE: see \"quote\"\n"},
    };
    std::string report;
    for (const auto& shape : shapes) {
        const auto text = repeated(shape.unit, 1200);
        const auto model = modelOf(openEnglish(std::string(shape.ext), bytes(text)));
        const size_t n = model->lines.size();
        std::vector<std::vector<syntax::Span>> expected(n);
        syntax::Lexer sequential(*model->grammar);
        for (size_t i = 0; i < n; ++i) sequential.line(model->line(i), model->line(i + 1), expected[i]);
        for (const size_t i : {0u, 1u, 2u, 255u, 256u, 257u, 333u, 511u, 512u, 513u, 700u, 767u, 768u, 769u, 1023u,
                               1024u, 1025u, 1199u}) {
            if (i >= n) continue;
            if (!equal(lexedAt(*model, i), expected[i]))
                report += std::format("{} line {}: the checkpointed state lexes it differently\n", shape.ext, i);
        }
    }
    if (!report.empty()) throw std::runtime_error("\n" + report);
}

EVE_TEST(text_page_render_time_budget) {
    const auto source = bigSource(2 * MiB + 4096);
    const auto doc = openEnglish(".c", bytes(source));
    const CpuClock cold;
    const auto top = pageOf(doc, 0);
    const double coldMs = cold.millis();
    CHECK(top.total > 20000 && top.visible < 40);

    const CpuClock jump;
    const auto distant = pageOf(doc, 1'000'000);
    const double jumpMs = jump.millis();
    CHECK(distant.first + distant.visible == top.total);

    double worst = 0;
    const auto timed = [&](size_t first) {
        const CpuClock start;
        pageOf(doc, first);
        worst = std::max(worst, start.millis());
    };
    for (size_t first = 0; first < 40; ++first) timed(first * 3);
    for (const size_t first : std::initializer_list<size_t>{500, 9000, 15000, 30000, 12345, 7, 25000}) timed(first);
    const CpuClock thumbnail;
    validate(take(doc.handler->render_thumbnail(doc, 256)), 256);
    const double thumbMs = thumbnail.millis();
    std::cout << std::format("  2 MiB C file (CPU time): cold page {:.1f} ms, jump to the end {:.1f} ms, cached page worst {:.1f} ms,"
                             " thumbnail {:.1f} ms\n", coldMs, jumpMs, worst, thumbMs) << std::flush;
    CHECK(coldMs < 3000 && jumpMs < 3000);
    CHECK(worst < 200);
    CHECK(thumbMs < 500);
}

EVE_TEST(text_dense_lines_keep_a_page_cheap) {
    // Every coloured run is a Direct2D draw call; a page of very dense lines colours only the start of each line.
    std::string line = "[1";
    for (int i = 1; i < 60; ++i) line += ",1";
    line += "]\n";
    const auto dense = repeated(line, 30);
    const auto doc = openEnglish(".json", bytes(dense));
    {
        syntax::Lexer lexer(syntax::grammarFor(".json"));
        std::vector<syntax::Span> spans;
        lexer.line(std::wstring(line.begin(), line.end() - 1), spans);
        size_t numbers = 0;
        for (const auto& span : spans) numbers += span.kind == Kind::number;
        CHECK(numbers == 60);   // the lexer itself is not limited
    }
    const auto page = pageOf(doc, 0);
    const auto g = txt::geometryOf({400, 400}, true);
    const float advance = g.advance(), step = g.step, gutter = txt::codeGutter(g, 30, true), top = txt::codeTop(g, true);
    const auto rows = static_cast<size_t>((400 - top) / step);
    CHECK(page.total == 30 && page.visible == rows);

    // Direction of the strongest ink of one character cell, which does not depend on how much the glyph covers.
    const auto tint = [&](size_t row, size_t column) {
        const float x0 = gutter + static_cast<float>(column) * advance, y0 = top + static_cast<float>(row) * step;
        const auto base = pixel(page.bitmap, page.bitmap.width - 3, static_cast<UINT>(y0 + step / 2));
        int strongest = 0;
        std::array<double, 3> out{};
        for (auto y = static_cast<UINT>(y0 + 2); y < static_cast<UINT>(y0 + step - 2); ++y)
            for (auto x = static_cast<UINT>(x0 + 1); x < static_cast<UINT>(x0 + advance - 1); ++x) {
                const auto p = pixel(page.bitmap, x, y);
                const int d = std::abs(p[0] - base[0]) + std::abs(p[1] - base[1]) + std::abs(p[2] - base[2]);
                if (d <= strongest) continue;
                strongest = d;
                for (size_t c = 0; c < 3; ++c) out[c] = double(int(p[c]) - int(base[c])) / d;
            }
        CHECK(strongest > 200);
        return out;
    };
    const auto apart = [](const std::array<double, 3>& a, const std::array<double, 3>& b) {
        return std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]);
    };
    const auto number = [&](size_t row, size_t k) { return tint(row, 1 + 2 * k); };   // "[1,1,1,..."
    for (const size_t row : {size_t{0}, rows / 2, rows - 1}) {
        CHECK(apart(number(row, 1), number(row, 6)) < .04);       // the first runs are coloured...
        CHECK(apart(number(row, 15), number(row, 27)) < .04);     // ...the rest of the line is plain
        CHECK(apart(number(row, 6), number(row, 15)) > .08);
    }
}

EVE_TEST(text_extreme_line_shapes_stay_fast) {
    const auto timed = [](auto&& body) {
        const CpuClock start;
        body();
        return start.millis();
    };
    // One 1 MB line.
    std::string single;
    while (single.size() < 1'000'000) single += "int x = 1; /* c */ \"s\" ";
    auto doc = openEnglish(".c", bytes(single));
    PreviewPage one{};
    const double singleMs = timed([&] { one = pageOf(doc, 0); });
    CHECK(one.visible == 1 && one.total == 0);
    const double repeatMs = timed([&] { pageOf(doc, 0); });
    CHECK(modelOf(doc)->lines.size() == 1);

    // 100k tiny lines.
    std::string tiny;
    for (int i = 0; i < 100'000; ++i) tiny += "a\n";
    doc = openEnglish(".py", bytes(tiny));
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.lines == 100'000 && properties.comment == L"100000 lines | UTF-8");
    PreviewPage middle{};
    const double tinyMs = timed([&] { middle = pageOf(doc, 50'000); });
    CHECK(middle.first == 50'000 && middle.total == 100'000);
    CHECK(pageOf(doc, 1'000'000).first == 100'000 - middle.visible);

    // 2 MiB of blank lines: the line index and the checkpoints are as big as they get.
    const std::string blank(2 * MiB, '\n');
    doc = openEnglish(".c", bytes(blank));
    PreviewPage blanks{};
    const double blankMs = timed([&] { blanks = pageOf(doc, 1'000'000); });
    CHECK(blanks.first == 1'000'000 && blanks.total == 2 * MiB);
    const std::string returns(2 * MiB, '\r');   // a lone CR is a line terminator too
    doc = openEnglish(".c", bytes(returns));
    CHECK(pageOf(doc, 0).total == 2 * MiB);
    std::cout << std::format("  1 MB line {:.1f}/{:.1f} ms, 100k lines {:.1f} ms, 2M blank lines {:.1f} ms\n", singleMs,
                             repeatMs, tinyMs, blankMs) << std::flush;
    CHECK(singleMs < 3000 && repeatMs < 1500 && tinyMs < 3000 && blankMs < 6000);
}

EVE_TEST(text_large_csv_and_json_scroll) {
    std::string csv = "id,name,value\n";
    for (size_t i = 0; csv.size() < 2 * MiB + 1000; ++i) csv += std::format("{},\"name, {}\",{}\n", i, i, i * 13 % 997);
    const auto doc = openEnglish(".csv", bytes(csv));
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.columns == 3 && properties.comment.ends_with(L"| First 2 MiB shown"));
    const auto middle = pageOf(doc, 20000);
    CHECK(middle.first == 20000 && middle.total == properties.lines && middle.total > 40000);
    CHECK(!same(middle.bitmap, pageOf(doc, 0).bitmap));

    std::string json = "{\n";
    for (size_t i = 0; json.size() < 3 * MiB; ++i) json += std::format("  \"key{}\": [1, 2.5, true, null, \"text\"],\n", i);
    json += "  \"end\": 0\n}\n";
    const auto big = openEnglish(".json", bytes(json));
    const auto page = pageOf(big, 30000);
    CHECK(page.first == 30000 && page.visible > 5 && page.total > 40000);
    CHECK(colors(page.bitmap) > 4);
}
