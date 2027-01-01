#include "harness.h"
#include "t_text_cpu.h"
#include "txt_diff.h"
using namespace eve;
using namespace tests;

// Diff and patch previews: the unified-diff parser, row colours, gutters, git mail patches and odd inputs.
namespace {
using txt::RowKind;

constexpr std::string_view gitDiff =
    "diff --git a/src/main.py b/src/main.py\n"
    "index 3f2a1b0..8c9d2e4 100644\n"
    "--- a/src/main.py\n"
    "+++ b/src/main.py\n"
    "@@ -10,5 +10,6 @@ int main() {\n"
    " int a = 1;\n"
    "-int b = 2;\n"
    "+int b = 3;\n"
    "+int c = 4;\n"
    " int z = 0;\n"
    " return a;\n"
    " }\n"
    "@@ -40,3 +41,3 @@ void tail() {\n"
    " x();\n"
    "-y();\n"
    "+z();\n"
    " w();\n"
    "diff --git a/notes.txt b/notes.txt\n"
    "index 1111111..2222222 100644\n"
    "--- a/notes.txt\n"
    "+++ b/notes.txt\n"
    "@@ -1,2 +1,2 @@\n"
    " keep\n"
    "-old\n"
    "+new\n";

// Twelve rows that alternate removed and added lines, so the coloured bands can be told apart by their order.
constexpr std::string_view alternating =
    "diff --git a/src/app.py b/src/app.py\n"
    "index 3f2a1b0..8c9d2e4 100644\n"
    "--- a/src/app.py\n"
    "+++ b/src/app.py\n"
    "@@ -1,5 +1,6 @@ def main():\n"
    " import os\n"
    "-import sys\n"
    "+import sys, json\n"
    " \n"
    " def run():\n"
    "-    return 1\n"
    "+    return 2\n"
    "+    # done\n";

constexpr std::string_view mbox =
    "From 3f2a1b0c4d5e6f708192a3b4c5d6e7f809a1b2c3 Mon Sep 17 00:00:00 2001\n"
    "From: Ada Lovelace <ada@example.org>\n"
    "Date: Tue, 1 Mar 2022 10:00:00 +0100\n"
    "Subject: [PATCH 2/3] Fix the parser\n"
    "\n"
    "Longer description of the change.\n"
    "\n"
    "Signed-off-by: Ada Lovelace <ada@example.org>\n"
    "---\n"
    " src/parser.c | 4 ++--\n"
    " 1 file changed, 2 insertions(+), 2 deletions(-)\n"
    "\n"
    "diff --git a/src/parser.c b/src/parser.c\n"
    "index 1111111..2222222 100644\n"
    "--- a/src/parser.c\n"
    "+++ b/src/parser.c\n"
    "@@ -10,4 +10,4 @@ int parse(void) {\n"
    "     int a = 1;\n"
    "-    int b = 2;\n"
    "+    int b = 3;\n"
    "     return a;\n"
    " }\n"
    "-- \n"
    "2.39.0\n";

constexpr std::string_view combined =
    "diff --cc file.txt\n"
    "index 1a2b3c,4d5e6f..7a8b9c\n"
    "--- a/file.txt\n"
    "+++ b/file.txt\n"
    "@@@ -1,3 -1,3 +1,3 @@@\n"
    "  keep\n"
    "- gone1\n"
    " -gone2\n"
    "++added\n"
    "  end\n";

struct Parsed {
    Document doc;
    std::shared_ptr<const txt::Model> model;
    std::shared_ptr<const txt::Diff> diff;
};
Parsed parsed(std::string_view text, std::string ext = ".diff", bool french = false) {
    Parsed p{french ? openFrench(std::move(ext), bytes(text)) : openEnglish(std::move(ext), bytes(text)), {}, {}};
    p.model = take(txt::load(p.doc, true));
    p.diff = txt::diffOf(*p.model);
    return p;
}
PreviewPage pageOf(const Document& doc, size_t first, UINT side = 400) {
    return take(doc.handler->render_preview_page(doc, side, first));
}
std::wstring detail(const Properties& properties, std::wstring_view label) {
    for (const auto& [key, value] : properties.details)
        if (key == label) return value;
    return L"<missing>";
}
bool same(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height &&
           std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}

// Coloured row bands, read at the right edge where no text is ever drawn. Works for both themes: added rows are
// greenish, removed rows reddish, everything else (page, file and hunk rows, context) is neutral or bluish.
struct Run {
    char kind;
    UINT from, length;
};
std::vector<Run> bands(const Bitmap& image) {
    std::vector<Run> runs;
    for (UINT y = 0; y < image.height; ++y) {
        const auto [b, g, r, a] = pixel(image, image.width - 3, y);
        const char kind = g > r + 8 && g > b + 4 ? 'G' : r > g + 8 && r > b + 8 ? 'R' : '.';
        if (kind == '.') continue;
        if (!runs.empty() && runs.back().kind == kind && runs.back().from + runs.back().length == y)
            ++runs.back().length;
        else
            runs.push_back({kind, y, 1});
    }
    return runs;
}
std::string order(const std::vector<Run>& runs) {
    std::string kinds;
    for (const auto& run : runs) kinds += run.kind;
    return kinds;
}
// True when something other than the row's own background is drawn in [x0, x1) x [y0, y1).
bool inked(const Bitmap& image, float x0, float x1, UINT y0, UINT y1) {
    for (UINT y = y0; y < y1; ++y) {
        const auto base = pixel(image, image.width - 3, y);
        for (auto x = static_cast<UINT>(x0); x < static_cast<UINT>(x1); ++x) {
            const auto p = pixel(image, x, y);
            for (size_t c = 0; c < 3; ++c)
                if (std::abs(int(p[c]) - int(base[c])) > 30) return true;
        }
    }
    return false;
}
struct Gutters {
    float oldFrom, oldTo, newFrom, newTo;
};
Gutters guttersOf(UINT side, size_t largest) {
    const float font = std::clamp(static_cast<float>(side) / 38, 10.f, 19.f);
    const float advance = font * .55f, margin = font * .45f;
    const float number = static_cast<float>(std::max<size_t>(2, std::to_string(largest).size())) * advance;
    const float xNew = margin + number + advance;
    return {margin, margin + number, xNew, xNew + number};
}

std::string bigDiff(size_t bytes) {
    std::string text;
    for (size_t f = 0; text.size() < bytes; ++f)
        text += std::format("diff --git a/src/file{0}.c b/src/file{0}.c\nindex 1111111..2222222 100644\n"
                            "--- a/src/file{0}.c\n+++ b/src/file{0}.c\n@@ -1,4 +1,4 @@ void f{0}() {{\n int a = {0};\n"
                            "-int b = 1;\n+int b = 2;\n return a;\n }}\n", f);
    return text;
}
}

EVE_TEST(text_diff_parses_a_git_diff) {
    const auto p = parsed(gitDiff);
    CHECK(p.diff);
    const auto& d = *p.diff;
    CHECK(d.files.size() == 2 && d.additions == 4 && d.deletions == 3 && d.hunks == 3 && !d.combined);
    CHECK(d.files[0].name == L"src/main.py" && d.files[0].added == 3 && d.files[0].removed == 2);
    CHECK(d.files[1].name == L"notes.txt" && d.files[1].added == 1 && d.files[1].removed == 1);
    CHECK(d.files[0].grammar == &syntax::grammarFor(".py") && d.files[1].grammar == &syntax::grammarFor(".txt"));
    CHECK(d.files[0].row == 0 && d.files[1].row == 17);
    CHECK(d.rows.size() == p.model->lines.size() && d.rows.size() == 25 && d.largest == 44);

    using K = RowKind;
    constexpr K kinds[]{K::file, K::meta, K::meta, K::meta, K::hunk, K::context, K::removed, K::added, K::added,
                        K::context, K::context, K::context, K::hunk, K::context, K::removed, K::added, K::context,
                        K::file, K::meta, K::meta, K::meta, K::hunk, K::context, K::removed, K::added};
    for (size_t i = 0; i < std::size(kinds); ++i) CHECK(d.rows[i].kind == kinds[i]);

    struct Numbers {
        size_t row;
        uint32_t before, after;
    };
    for (const auto& n : {Numbers{4, 10, 10}, Numbers{5, 10, 10}, Numbers{6, 11, 0}, Numbers{7, 0, 11},
                          Numbers{8, 0, 12}, Numbers{9, 12, 13}, Numbers{10, 13, 14}, Numbers{11, 14, 15},
                          Numbers{12, 40, 41}, Numbers{13, 40, 41}, Numbers{14, 41, 0}, Numbers{15, 0, 42},
                          Numbers{16, 42, 43}, Numbers{22, 1, 1}, Numbers{23, 2, 0}, Numbers{24, 0, 2}})
        CHECK(d.rows[n.row].oldNumber == n.before && d.rows[n.row].newNumber == n.after);
    for (const size_t i : {5u, 6u, 7u, 16u, 23u}) CHECK(d.rows[i].marks == 1);
}

EVE_TEST(text_diff_properties_summarise_the_change) {
    const auto p = parsed(gitDiff);
    const auto properties = take(p.doc.handler->read_properties(p.doc));
    CHECK(properties.comment == L"2 files changed, +4 -3 | UTF-8");
    CHECK(properties.lines == 25 && properties.encoding == L"UTF-8");
    CHECK(detail(properties, L"Files changed") == L"2" && detail(properties, L"Additions") == L"4" &&
          detail(properties, L"Deletions") == L"3");

    const auto one = parsed(alternating);
    CHECK(take(one.doc.handler->read_properties(one.doc)).comment == L"1 file changed, +3 -2 | UTF-8");

    const auto french = parsed(gitDiff, ".diff", true);
    const auto fr = take(french.doc.handler->read_properties(french.doc));
    CHECK(fr.comment == L"2 fichiers modifiés, +4 -3 | UTF-8");
    CHECK(detail(fr, L"Fichiers modifiés") == L"2" && detail(fr, L"Ajouts") == L"4" &&
          detail(fr, L"Suppressions") == L"3");
    const auto single = parsed(alternating, ".patch", true);
    CHECK(take(single.doc.handler->read_properties(single.doc)).comment == L"1 fichier modifié, +3 -2 | UTF-8");
}

EVE_TEST(text_diff_rows_are_coloured_by_kind) {
    const auto p = parsed(alternating);
    const auto page = pageOf(p.doc, 0);
    CHECK(page.first == 0 && page.visible == 13 && page.total == 0);
    const auto runs = bands(page.bitmap);
    CHECK(order(runs) == "RGRG");
    const UINT row = runs[0].length;
    CHECK(row > 8);
    CHECK(runs[1].length + 3 >= row && runs[1].length <= row + 3);   // one row each
    CHECK(runs[3].length + 4 >= 2 * row && runs[3].length <= 2 * row + 4);   // two added rows in a row
    CHECK(runs[0].from < runs[1].from && runs[1].from < runs[2].from && runs[2].from < runs[3].from);

    // The summary strip at the top is painted in the preview, and nothing is drawn below the last row.
    const auto top = pixel(page.bitmap, page.bitmap.width - 3, 2), bottom = pixel(page.bitmap, page.bitmap.width - 3, 397);
    CHECK(top != bottom);
    CHECK(colors(page.bitmap) > 6);
}

EVE_TEST(text_diff_has_two_line_number_gutters) {
    const auto p = parsed(alternating);
    const auto page = pageOf(p.doc, 0);
    const auto runs = bands(page.bitmap);
    CHECK(order(runs) == "RGRG");
    const auto g = guttersOf(400, p.diff->largest);
    const auto rowInk = [&](const Run& run, float from, float to) {
        return inked(page.bitmap, from, to, run.from + 3, run.from + run.length - 3);
    };
    CHECK(rowInk(runs[0], g.oldFrom, g.oldTo) && !rowInk(runs[0], g.newFrom, g.newTo));   // removed: old number only
    CHECK(!rowInk(runs[1], g.oldFrom, g.oldTo) && rowInk(runs[1], g.newFrom, g.newTo));   // added: new number only
    CHECK(rowInk(runs[2], g.oldFrom, g.oldTo) && !rowInk(runs[2], g.newFrom, g.newTo));
    CHECK(!rowInk(runs[3], g.oldFrom, g.oldTo) && rowInk(runs[3], g.newFrom, g.newTo));
    // Context rows (no band) carry both numbers: the row right below the first pair.
    const UINT between = runs[1].from + runs[1].length, row = runs[0].length;
    CHECK(inked(page.bitmap, g.oldFrom, g.oldTo, between + 2, between + row - 2) &&
          inked(page.bitmap, g.newFrom, g.newTo, between + 2, between + row - 2));
}

EVE_TEST(text_diff_thumbnail_is_a_striped_card) {
    const auto p = parsed(alternating);
    const auto card = take(p.doc.handler->render_thumbnail(p.doc, 128));
    validate(card, 128);
    const auto stripes = order(bands(card));
    CHECK(stripes.contains('R') && stripes.contains('G'));
    CHECK(stripes.substr(0, 2) == "RG");
    CHECK(colors(card) > 6);

    // The card leaves out mail headers and git plumbing so its first screenful already shows the changes.
    std::string patch(mbox);
    const auto at = patch.find("Longer description");
    for (int i = 0; i < 60; ++i) patch.insert(at, std::format("Message line {}\n", i));
    const auto mail = parsed(patch, ".patch");
    CHECK(mail.diff && mail.diff->files.size() == 1);
    const auto mailCard = take(mail.doc.handler->render_thumbnail(mail.doc, 128));
    const auto cardOrder = order(bands(mailCard));
    CHECK(cardOrder.contains('R') && cardOrder.contains('G'));
    // The preview starts with the message, so the changes only appear after scrolling to them.
    CHECK(bands(pageOf(mail.doc, 0).bitmap).empty());
    CHECK(order(bands(pageOf(mail.doc, 1000).bitmap)) == "RG");
}

EVE_TEST(text_diff_reads_git_mail_patches) {
    const auto p = parsed(mbox, ".patch");
    CHECK(p.diff);
    const auto& d = *p.diff;
    CHECK(d.files.size() == 1 && d.files[0].name == L"src/parser.c" && d.additions == 1 && d.deletions == 1 && d.hunks == 1);
    for (size_t i = 0; i < 12; ++i) CHECK(d.rows[i].kind == RowKind::mail);   // From, Date, Subject, message, diffstat
    CHECK(d.rows[12].kind == RowKind::file && d.rows[16].kind == RowKind::hunk);
    CHECK(d.rows[17].kind == RowKind::context && d.rows[18].kind == RowKind::removed && d.rows[19].kind == RowKind::added);
    CHECK(d.rows[22].kind == RowKind::trailer && d.rows[23].kind == RowKind::trailer);   // "-- " and the git version
    CHECK(d.rows[22].oldNumber == 0 && d.rows[23].newNumber == 0);
    CHECK(take(p.doc.handler->read_properties(p.doc)).comment == L"1 file changed, +1 -1 | UTF-8");
    const auto page = pageOf(p.doc, 0);
    validate(page.bitmap, 400);
    CHECK(order(bands(page.bitmap)) == "RG");

    // A series of patches in one mbox: each "From <sha>" line starts a new message.
    const std::string series = std::string(mbox) + std::string(mbox);
    const auto many = parsed(series, ".patch");
    CHECK(many.diff && many.diff->files.size() == 2 && many.diff->additions == 2 && many.diff->hunks == 2);
    CHECK(many.diff->rows[24].kind == RowKind::mail);
}

EVE_TEST(text_diff_reads_combined_diffs) {
    const auto p = parsed(combined);
    CHECK(p.diff && p.diff->combined && p.diff->files.size() == 1 && p.diff->files[0].name == L"file.txt");
    const auto& d = *p.diff;
    CHECK(d.additions == 1 && d.deletions == 2 && d.hunks == 1);
    using K = RowKind;
    constexpr K kinds[]{K::file, K::meta, K::meta, K::meta, K::hunk, K::context, K::removed, K::removed, K::added,
                        K::context};
    for (size_t i = 0; i < std::size(kinds); ++i) CHECK(d.rows[i].kind == kinds[i]);
    CHECK(d.rows[4].marks == 2 && d.rows[5].marks == 2 && d.rows[9].marks == 2);
    CHECK(d.rows[5].newNumber == 1 && d.rows[6].newNumber == 0 && d.rows[7].newNumber == 0);
    CHECK(d.rows[8].newNumber == 2 && d.rows[9].newNumber == 3);
    const auto page = pageOf(p.doc, 0);
    validate(page.bitmap, 400);
    CHECK(order(bands(page.bitmap)) == "RG");
    validate(take(p.doc.handler->render_thumbnail(p.doc, 96)), 96);
}

EVE_TEST(text_diff_handles_binary_files_and_missing_newlines) {
    const auto binary = parsed("diff --git a/logo.png b/logo.png\nnew file mode 100644\nindex 0000000..e69de29\n"
                               "Binary files /dev/null and b/logo.png differ\ndiff --git a/README.md b/README.md\n"
                               "index 1111111..2222222 100644\n--- a/README.md\n+++ b/README.md\n@@ -1 +1,2 @@\n"
                               " # Title\n+More text\n");
    CHECK(binary.diff && binary.diff->files.size() == 2 && binary.diff->hunks == 1 && binary.diff->additions == 1);
    CHECK(binary.diff->rows[1].kind == RowKind::meta && binary.diff->rows[3].kind == RowKind::meta);
    CHECK(binary.diff->files[0].name == L"logo.png" && binary.diff->files[0].added == 0);
    CHECK(take(binary.doc.handler->read_properties(binary.doc)).comment == L"2 files changed, +1 -0 | UTF-8");

    const auto only = parsed("diff --git a/x.bin b/x.bin\nindex 1..2 100644\nBinary files a/x.bin and b/x.bin differ\n", ".patch");
    CHECK(only.diff && only.diff->hunks == 0 && only.diff->files.size() == 1);
    CHECK(take(only.doc.handler->read_properties(only.doc)).comment == L"1 file changed, +0 -0 | UTF-8");
    validate(pageOf(only.doc, 0).bitmap, 400);
    validate(take(only.doc.handler->render_thumbnail(only.doc, 96)), 96);

    const auto literal = parsed("diff --git a/a.bin b/a.bin\nnew file mode 100644\nindex 0000000..1234567\nGIT binary patch\n"
                                "literal 12\nTcmZQzU|?Wj-+1B0x+\n\nliteral 0\nHcmV?d00001\n\n"
                                "diff --git a/b.txt b/b.txt\n--- a/b.txt\n+++ b/b.txt\n@@ -1 +1 @@\n-x\n+y\n");
    CHECK(literal.diff && literal.diff->files.size() == 2 && literal.diff->additions == 1 && literal.diff->deletions == 1);
    CHECK(literal.diff->rows[4].kind == RowKind::meta && literal.diff->rows[8].kind == RowKind::meta);

    const auto marker = parsed("diff --git a/a.txt b/a.txt\nindex 1..2 100644\n--- a/a.txt\n+++ b/a.txt\n@@ -1,2 +1,2 @@\n"
                               " first\n-last\n\\ No newline at end of file\n+last!\n\\ No newline at end of file\n");
    const auto& rows = marker.diff->rows;
    CHECK(rows[5].kind == RowKind::context && rows[6].kind == RowKind::removed && rows[7].kind == RowKind::note);
    CHECK(rows[8].kind == RowKind::added && rows[9].kind == RowKind::note);
    CHECK(rows[6].oldNumber == 2 && rows[8].newNumber == 2);   // the notes do not take a line number
    CHECK(marker.diff->additions == 1 && marker.diff->deletions == 1);
    validate(pageOf(marker.doc, 0).bitmap, 400);

    const auto rename = parsed("diff --git a/old.c b/new.c\nsimilarity index 90%\nrename from old.c\nrename to new.c\n"
                               "index 1..2 100644\n--- a/old.c\n+++ b/new.c\n@@ -1 +1 @@\n-a\n+b\n");
    CHECK(rename.diff && rename.diff->files[0].name == L"old.c \u2192 new.c" && rename.diff->files[0].grammar == &syntax::grammarFor(".c"));
}

EVE_TEST(text_diff_falls_back_to_plain_text_for_other_formats) {
    const auto normal = parsed("2c2\n< old line\n---\n> new line\n");
    CHECK(!normal.diff);
    CHECK(take(normal.doc.handler->read_properties(normal.doc)).comment == L"4 lines | UTF-8");
    const auto page = pageOf(normal.doc, 0);
    CHECK(page.visible == 4 && page.total == 0);
    CHECK(bands(page.bitmap).empty());   // coloured by the diff lexer, not banded

    const auto context = parsed("*** a.txt\t2020-01-01\n--- b.txt\t2020-01-02\n***************\n*** 1,3 ****\n  a\n! b\n  c\n"
                                "--- 1,3 ----\n  a\n! x\n  c\n", ".patch");
    CHECK(!context.diff);
    CHECK(take(context.doc.handler->read_properties(context.doc)).lines == 11);
    validate(take(context.doc.handler->render_preview(context.doc, 200)), 200);
    validate(take(context.doc.handler->render_thumbnail(context.doc, 96)), 96);

    for (const std::string_view text : {"Just a note that happens to be called .patch\nNothing else\n", "\n", "@@\n", "diff\n", "--- a\n"}) {
        const auto odd = parsed(text, ".patch");
        CHECK(!odd.diff);
        validate(pageOf(odd.doc, 0).bitmap, 400);
    }
}

EVE_TEST(text_diff_tolerates_sloppy_patches) {
    // diff -u output has no "diff" line: the "---"/"+++" pair names the file.
    const auto plain = parsed("--- old.txt\t2020-01-01 10:00:00.000000000 +0000\n+++ new.txt\t2020-01-02 10:00:00.000000000 +0000\n"
                              "@@ -1,2 +1,2 @@\n same\n-old\n+new\n");
    CHECK(plain.diff && plain.diff->files.size() == 1 && plain.diff->files[0].name == L"new.txt");
    CHECK(plain.diff->additions == 1 && plain.diff->deletions == 1);

    // Two files without "diff" lines.
    const auto pair = parsed("--- a/x.c\n+++ b/x.c\n@@ -1 +1 @@\n-a\n+b\n--- a/y.c\n+++ b/y.c\n@@ -1 +1 @@\n-c\n+d\n");
    CHECK(pair.diff && pair.diff->files.size() == 2 && pair.diff->files[1].name == L"y.c");

    // A hunk with no file header at all, and extra lines the header did not count.
    const auto bare = parsed("@@ -1,1 +1,1 @@\n-a\n+b\n+c\n d\n");
    CHECK(bare.diff && bare.diff->files.size() == 1 && bare.diff->additions == 2 && bare.diff->deletions == 1);
    CHECK(bare.diff->rows[3].kind == RowKind::added && bare.diff->rows[3].newNumber == 2);
    CHECK(bare.diff->rows[4].kind == RowKind::context);

    // Stripped blank context lines, CRLF endings, empty added lines, no final newline.
    const auto crlf = parsed("--- a/f\r\n+++ b/f\r\n@@ -1,4 +1,5 @@\r\n one\r\n\r\n-two\r\n+\r\n+tw0\r\n three", ".diff");
    CHECK(crlf.diff && crlf.diff->rows.size() == 9);
    CHECK(crlf.diff->rows[4].kind == RowKind::context && crlf.diff->rows[4].oldNumber == 2 && crlf.diff->rows[4].newNumber == 2);
    CHECK(crlf.diff->rows[6].kind == RowKind::added && crlf.diff->rows[7].kind == RowKind::added);
    CHECK(crlf.diff->additions == 2 && crlf.diff->deletions == 1);
    validate(pageOf(crlf.doc, 0).bitmap, 400);

    // New and deleted files: one side of the numbering is empty.
    const auto created = parsed("diff --git a/n b/n\nnew file mode 100644\n--- /dev/null\n+++ b/n\n@@ -0,0 +1,2 @@\n+a\n+b\n");
    CHECK(created.diff && created.diff->additions == 2 && created.diff->files[0].name == L"n");
    CHECK(created.diff->rows[5].newNumber == 1 && created.diff->rows[6].newNumber == 2 && created.diff->rows[5].oldNumber == 0);
    const auto removed = parsed("diff --git a/n b/n\ndeleted file mode 100644\n--- a/n\n+++ /dev/null\n@@ -1,2 +0,0 @@\n-a\n-b\n");
    CHECK(removed.diff && removed.diff->deletions == 2);

    // Absurd numbers and a hunk header inside the function context must not confuse the parser.
    const auto huge = parsed("--- a\n+++ b\n@@ -99999999999999,5 +1,1 @@\n-x\n+y\n");
    validate(pageOf(huge.doc, 0).bitmap, 400);
    const auto inner = parsed("--- a\n+++ b\n@@ -1 +1 @@ int f() { // @@ -5 +5 @@\n-x\n+y\n");
    CHECK(inner.diff && inner.diff->hunks == 1 && inner.diff->additions == 1);

    // Long lines, tabs and control characters in the changed text.
    const std::string rough = "--- a\n+++ b\n@@ -1,2 +1,2 @@\n-\tindented\twith\ttabs\n+" + std::string(5000, 'x') +
                              "\n \x01\x02 control\x7f\n";
    const auto odd = parsed(rough);
    CHECK(odd.diff && odd.diff->additions == 1);
    validate(pageOf(odd.doc, 0).bitmap, 400);
    validate(take(odd.doc.handler->render_thumbnail(odd.doc, 64)), 64);
}

EVE_TEST(text_diff_rejects_binary_content) {
    Buffer binary(4000, std::byte{0});
    for (size_t i = 0; i < binary.size(); i += 7) binary[i] = static_cast<std::byte>('+');
    CHECK(!HandlerRegistry{}.open(".diff", take(IByteStream::fromMemory(binary))));
    CHECK(!HandlerRegistry{}.open(".patch", take(IByteStream::fromMemory(binary))));
}

EVE_TEST(text_diff_scrolls_through_a_big_patch) {
    const auto source = bigDiff(2 * MiB + 5000);
    const auto p = parsed(source);
    CHECK(p.model->truncated && p.diff && p.diff->files.size() > 8000);
    const auto properties = take(p.doc.handler->read_properties(p.doc));
    CHECK(properties.comment.ends_with(L"| First 2 MiB shown"));
    CHECK(properties.lines == p.diff->rows.size());
    CHECK(properties.lines > 80000);

    const auto top = pageOf(p.doc, 0);
    CHECK(top.first == 0 && top.total == properties.lines && top.visible < 40);
    const auto middle = pageOf(p.doc, 50000);
    CHECK(middle.first == 50000 && middle.total == top.total && !same(top.bitmap, middle.bitmap));
    const auto tail = pageOf(p.doc, 1'000'000'000);
    CHECK(tail.first == top.total - tail.visible);
    const CpuClock running;
    for (size_t first = 30000; first < 30060; ++first) pageOf(p.doc, first);
    const double each = running.millis() / 60;
    std::cout << std::format("  2 MiB diff: {:.1f} ms of CPU per page\n", each) << std::flush;
    CHECK(each < 200);
    validate(take(p.doc.handler->render_thumbnail(p.doc, 256)), 256);
}

EVE_TEST(text_diff_fuzz) {
    fuzz(".diff", bytes(gitDiff), 64);
    fuzz(".patch", bytes(mbox), 64);
    fuzz(".diff", bytes(combined), 48);
    fuzz(".patch", bytes(alternating), 48);
}
