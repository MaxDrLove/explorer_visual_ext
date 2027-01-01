#include "harness.h"
#include "txt_doc.h"
#include <set>
using namespace eve;
using namespace tests;

// CodeTextHandler: extension coverage, decoding, probing, tabs/control masking and the French labels.
namespace {
using syntax::Kind;

constexpr std::string_view requested[]{
    ".jsx", ".mjs", ".cjs", ".mts", ".cts", ".css", ".scss", ".sass", ".less", ".vue", ".svelte", ".astro",
    ".graphql", ".gql",
    ".kt", ".kts", ".swift", ".dart", ".rb", ".php", ".lua", ".r", ".jl", ".scala", ".zig", ".nim", ".ex", ".exs",
    ".erl", ".hs", ".ml", ".clj", ".fs", ".fsx", ".vb", ".asm", ".s", ".proto", ".prisma",
    ".glsl", ".hlsl", ".wgsl", ".metal", ".frag", ".vert", ".comp", ".cu", ".cuh",
    ".mdx", ".rst", ".adoc", ".tex", ".bib", ".org", ".properties", ".conf", ".cfg", ".tf", ".tfvars", ".hcl",
    ".nix", ".gradle", ".mk", ".psm1", ".psd1", ".bash", ".zsh", ".fish", ".cmd", ".ps1",
    ".diff", ".patch", ".ndjson", ".ass", ".ssa", ".sub", ".lrc", ".rdp"};

struct Sample {
    std::string_view ext, text;
};
// One compact, real-looking file per requested extension.
constexpr Sample samples[]{
    {".jsx", "const App = () => <div className=\"app\">Hi {name}</div>;\nexport default App;\n"},
    {".mjs", "import fs from 'node:fs';\nexport const size = fs.statSync('a').size;\n"},
    {".cjs", "const path = require('path');\nmodule.exports = { root: path.resolve('.') };\n"},
    {".mts", "export const total: number = items.length;\nexport type Id = string;\n"},
    {".cts", "import lib = require('lib');\nexport = lib;\n"},
    {".css", "body { color: #333; margin: 0 auto; }\n/* note */\na:hover { text-decoration: underline; }\n"},
    {".scss", "$brand: #08f;\n.card { .title { color: $brand; } }\n// note\n"},
    {".sass", "$brand: #08f\n.card\n  color: $brand\n"},
    {".less", "@brand: #08f;\n.card { color: @brand; }\n"},
    {".vue", "<template>\n  <p>{{ msg }}</p>\n</template>\n<script>\nexport default { data: () => ({ msg: 'hi' }) }\n"
             "</script>\n<style scoped>\np { color: red; }\n</style>\n"},
    {".svelte", "<script>\n  let count = 0;\n</script>\n<button on:click={() => count++}>{count}</button>\n"},
    {".astro", "---\nconst title = \"Home\";\n---\n<h1>{title}</h1>\n"},
    {".graphql", "type Query {\n  user(id: ID!): User\n}\n"},
    {".gql", "query Me { me { id name } }\n"},
    {".kt", "fun main() {\n    println(\"hi\")\n}\n"},
    {".kts", "plugins { kotlin(\"jvm\") version \"1.9.0\" }\n"},
    {".swift", "let answer: Int = 42\nprint(\"hi \\(answer)\")\n"},
    {".dart", "void main() {\n  print('hi');\n}\n"},
    {".rb", "def hi(name)\n  puts \"hi #{name}\"\nend\n"},
    {".php", "<?php\nfunction hi($n) { echo \"hi $n\"; }\n"},
    {".lua", "local answer = 42\nprint(answer) -- done\n"},
    {".r", "x <- c(1, 2, 3)\nprint(mean(x))\n"},
    {".jl", "function f(x)\n    return x + 1\nend\n"},
    {".scala", "object Main extends App {\n  println(\"hi\")\n}\n"},
    {".zig", "const std = @import(\"std\");\npub fn main() void {}\n"},
    {".nim", "proc hi() =\n  echo \"hi\"\n"},
    {".ex", "defmodule A do\n  def hi, do: :ok\nend\n"},
    {".exs", "IO.puts(\"hi\")\n"},
    {".erl", "-module(a).\nhi() -> ok.\n"},
    {".hs", "main :: IO ()\nmain = putStrLn \"hi\"\n"},
    {".ml", "let x = 5 in\nprint_int x\n"},
    {".clj", "(defn hi [] (println \"hi\"))\n"},
    {".fs", "let x = 5\nprintfn \"%d\" x\n"},
    {".fsx", "open System\nlet x = 1\n"},
    {".vb", "Module M\n    Sub Main()\n    End Sub\nEnd Module\n"},
    {".asm", "section .text\n_start: mov eax, 1 ; exit\n"},
    {".s", "    .text\n    .globl main\nmain:\n    ret\n"},
    {".proto", "syntax = \"proto3\";\nmessage A { int32 id = 1; }\n"},
    {".prisma", "model User {\n  id Int @id @default(autoincrement())\n}\n"},
    {".glsl", "#version 450\nvoid main() { gl_Position = vec4(0.0); }\n"},
    {".hlsl", "float4 main() : SV_Target { return float4(1, 0, 0, 1); }\n"},
    {".wgsl", "@fragment fn main() -> @location(0) vec4<f32> { return vec4<f32>(1.0); }\n"},
    {".metal", "kernel void k(device float* a [[buffer(0)]]) { a[0] = 1.0; }\n"},
    {".frag", "#version 330\nout vec4 color;\nvoid main() { color = vec4(1.0); }\n"},
    {".vert", "#version 330\nvoid main() { gl_Position = vec4(0.0); }\n"},
    {".comp", "#version 430\nlayout(local_size_x = 8) in;\nvoid main() {}\n"},
    {".cu", "__global__ void k(float* a) { a[threadIdx.x] = 1.0f; }\n"},
    {".cuh", "__device__ int twice(int v);\n"},
    {".mdx", "# Title\n\nimport Chart from './chart'\n\n<Chart data={[1, 2]} />\n"},
    {".rst", "Title\n=====\n\n.. note:: hi\n"},
    {".adoc", "= Title\n\n== Section\n\n* item\n"},
    {".tex", "\\documentclass{article}\n\\begin{document}\nHi $x^2$\n\\end{document}\n"},
    {".bib", "@article{key, title={T}, year=2020}\n"},
    {".org", "* TODO Task :work:\n  body\n#+BEGIN_SRC c\nint x;\n#+END_SRC\n"},
    {".properties", "# comment\nkey=value\nother : more\n"},
    {".conf", "[main]\nkey = value\n# note\n"},
    {".cfg", "[main]\nkey = value\n; note\n"},
    {".tf", "resource \"aws_s3_bucket\" \"b\" {\n  bucket = \"x\"\n}\n"},
    {".tfvars", "region = \"eu-west-1\"\ncount = 3\n"},
    {".hcl", "job \"web\" {\n  count = 2\n}\n"},
    {".nix", "{ pkgs }: pkgs.mkShell { buildInputs = [ pkgs.git ]; }\n"},
    {".gradle", "plugins { id 'java' }\ndependencies { implementation 'a:b:1' }\n"},
    {".mk", "all: main.o\n\tgcc -o app main.o\n"},
    {".psm1", "function Get-Thing { param($x) $x }\nExport-ModuleMember -Function Get-Thing\n"},
    {".psd1", "@{ ModuleVersion = '1.0' }\n"},
    {".bash", "#!/bin/bash\necho \"hi $USER\"\n"},
    {".zsh", "autoload -U compinit\ncompinit\n"},
    {".fish", "function hi\n    echo hi\nend\n"},
    {".cmd", "@echo off\nset X=1\n"},
    {".ps1", "Get-ChildItem | Select-Object Name\n"},
    {".diff", "--- a/x.c\n+++ b/x.c\n@@ -1,2 +1,2 @@\n keep\n-old\n+new\n"},
    {".patch", "--- a/x.c\n+++ b/x.c\n@@ -1,2 +1,2 @@\n keep\n-old\n+new\n"},
    {".ndjson", "{\"a\":1}\n{\"a\":2}\n"},
    {".ass", "[Script Info]\nTitle: T\n[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
             "Dialogue: 0,0:00:01.00,0:00:02.00,Default,,0,0,0,,Hi\n"},
    {".ssa", "[Script Info]\nTitle: T\n[Events]\nFormat: Marked, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
             "Dialogue: Marked=0,0:00:01.00,0:00:02.00,Default,,0,0,0,,Hi\n"},
    {".sub", "{1}{25}Hello|world\n{30}{60}Bye\n"},
    {".lrc", "[ti:T]\n[00:01.00]Hello\n"},
    {".rdp", "screen mode id:i:2\nfull address:s:server.example.com\nusername:s:CORP\\alice\n"
             "password 51:b:01000000D08C9DDF0115D1118C7A00C04FC297EB\nalternate shell:s:\n"},
    // Formats that were already handled, so the table covers the whole extension list.
    {".srt", "1\n00:00:01,000 --> 00:00:02,000\nHi\n"},
    {".vtt", "WEBVTT\n\n00:01.000 --> 00:02.000\nHi\n"},
    {".json", "{\"a\": [1, 2, {\"b\": null}]}\n"},
    {".csv", "a,b\n1,2\n"},
    {".md", "# Title\n\ntext\n"},
    {".py", "def f():\n    return 1\n"},
    {".c", "int main(void) { return 0; }\n"},
    {".yaml", "key: value\nlist:\n  - a\n"},
};

Kind legacyKind(std::string_view ext, std::initializer_list<std::wstring_view> lines, std::wstring_view token) {
    syntax::Lexer lexer(syntax::grammarFor(ext));
    std::vector<syntax::Span> spans;
    std::wstring_view last;
    for (const auto line : lines) {
        spans.clear();
        lexer.line(line, spans);
        last = line;
    }
    const auto at = last.find(token);
    CHECK(at != std::wstring_view::npos);
    for (const auto& span : spans)
        if (span.start <= at && at < span.start + span.length) return span.kind;
    return Kind::plain;
}

Buffer utf16(std::u16string_view text, bool little) {
    Buffer out{static_cast<std::byte>(little ? 0xff : 0xfe), static_cast<std::byte>(little ? 0xfe : 0xff)};
    for (const char16_t c : text) {
        const auto low = static_cast<std::byte>(c & 255), high = static_cast<std::byte>(c >> 8);
        out.push_back(little ? low : high);
        out.push_back(little ? high : low);
    }
    return out;
}
// `length` letters with a control character every `every` characters.
std::string noisy(size_t length, size_t every, char control = '\x02') {
    std::string s(length, 'a');
    for (size_t i = every - 1; i < length; i += every) s[i] = control;
    return s;
}
Buffer vobSub() {
    // An MPEG program stream pack header followed by a private-stream-1 packet, as found in .sub files next to .idx.
    return buffer("\x00\x00\x01\xba\x44\x00\x04\x00\x04\x01\x89\xc3\xf8\x00\x00\x01\xbd\x07\xec\x81\x80\x05\x21\x00\x01\x00\x01"sv);
}
std::wstring modelText(std::string ext, Bytes data, std::wstring* encoding = nullptr) {
    auto doc = openEnglish(std::move(ext), data);
    const auto model = take(txt::load(doc, true));
    if (encoding) *encoding = model->encoding;
    return model->text;
}
std::string_view sampleOf(std::string_view ext) {
    const auto hit = std::ranges::find(samples, ext, &Sample::ext);
    CHECK(hit != std::end(samples));
    return hit->text;
}
}

EVE_TEST(text_requested_extensions_resolve_to_code_handler) {
    const HandlerRegistry registry;
    std::string wrong;
    for (const auto ext : requested) {
        const auto* handler = registry.lookup(ext);
        if (!handler || handler->name() != "CodeTextHandler") wrong += std::format(" {}", ext);
        if (!syntax::highlighted(ext)) wrong += std::format(" {}(no grammar)", ext);
    }
    if (!wrong.empty()) throw std::runtime_error("not handled by CodeTextHandler:" + wrong);
    // Formats owned by another module stay out of this handler.
    for (const auto ext : {".geojson", ".har", ".ipynb", ".kml", ".gpx"}) {
        const auto* handler = registry.lookup(ext);
        CHECK(!handler || handler->name() != "CodeTextHandler");
    }
}

EVE_TEST(text_extension_list_is_consistent) {
    const auto list = codeText().extensions();
    std::set<std::string_view> seen;
    for (const auto ext : list) {
        CHECK(ext.size() > 1 && ext.front() == '.');
        CHECK(std::ranges::none_of(ext, [](char c) { return c >= 'A' && c <= 'Z'; }));
        CHECK(seen.insert(ext).second);
        CHECK(HandlerRegistry{}.lookup(ext) == &codeText());
    }
    for (const auto ext : requested) CHECK(seen.contains(ext));
    CHECK(codeText().name() == "CodeTextHandler");
    CHECK(codeText().range_read());
    // Windows already handles these, so they must never be claimed here.
    for (const auto ext : HandlerRegistry::kWindowsNativeBlocklist) CHECK(!seen.contains(ext));
}

EVE_TEST(text_every_extension_has_a_sample_that_renders) {
    for (const auto ext : requested)
        CHECK(std::ranges::any_of(samples, [&](const Sample& s) { return s.ext == ext; }));
    for (const auto& [ext, text] : samples) {
        const auto properties = check(std::string(ext), bytes(text));
        // Markdown is drawn by the rich document handler, which reports headings, links and words instead.
        if (HandlerRegistry{}.lookup(ext) == &codeText()) CHECK(properties.lines >= 1 && properties.encoding == L"UTF-8");
        auto doc = open(std::string(ext), bytes(text));
        const auto preview = take(doc.handler->render_preview(doc, 256));
        validate(preview, 256);
        CHECK(colors(preview, 8) > 3);   // background, text and anti-aliasing: not a blank card
    }
}

EVE_TEST(text_legacy_behaviour) {
    // These assertions also live in core_legacy, which stops early while the archive modules are missing.
    CHECK(check(".json", bytes("{\"key\": 42}\n")).lines == 1);
    CHECK(check(".webmanifest", bytes(R"({"name":"App","icons":[{"src":"a.png","sizes":"192x192"}]})")).lines == 1);
    CHECK(syntax::highlighted(".webmanifest") && syntax::highlighted(".py") && !syntax::highlighted(".ff"));
    constexpr auto manifest = LR"({"name": "Demo", "size": 42, "standalone": true})"sv;
    CHECK(legacyKind(".webmanifest", {manifest}, L"\"name\"") == Kind::property);
    CHECK(legacyKind(".webmanifest", {manifest}, L"\"Demo\"") == Kind::string);
    CHECK(legacyKind(".webmanifest", {manifest}, L"42") == Kind::number);
    CHECK(legacyKind(".webmanifest", {manifest}, L"true") == Kind::keyword);
    CHECK(legacyKind(".py", {L"def load(path):  # read"}, L"def") == Kind::keyword);
    CHECK(legacyKind(".py", {L"def load(path):  # read"}, L"# read") == Kind::comment);
    CHECK(legacyKind(".py", {L"text = \"\"\"doc", L"still a string"}, L"still") == Kind::string);
    CHECK(legacyKind(".c", {L"/* start", L"still a comment */ int a;"}, L"still") == Kind::comment);
    CHECK(legacyKind(".c", {L"/* start", L"still a comment */ int a;"}, L"int") != Kind::comment);
    CHECK(legacyKind(".md", {L"# Title"}, L"Title") == Kind::heading);
    CHECK(legacyKind(".md", {L"```python", L"def f(): pass"}, L"def") == Kind::keyword);
    CHECK(legacyKind(".md", {L"```python", L"def f(): pass", L"```", L"def plain"}, L"def") == Kind::plain);
    CHECK(legacyKind(".diff", {L"+added line"}, L"added") == Kind::added);
    CHECK(legacyKind(".diff", {L"-removed line"}, L"removed") == Kind::removed);
    CHECK(legacyKind(".css", {L"a { color: red; }"}, L"color") == Kind::property);
    CHECK(legacyKind(".unknown", {L"def keyword"}, L"def") == Kind::plain);

    CHECK(check(".csv", bytes("a,b\n\"c,d\",e\n")).columns == 2);
    auto csv = open(".csv", bytes("\"a,b,c,d\";b;c\n1;2;3\n"));
    csv.language = Language{MAKELANGID(LANG_FRENCH, SUBLANG_FRENCH_CANADIAN)};
    const auto french = take(csv.handler->read_properties(csv));
    CHECK(french.columns == 3 && french.comment == L"2 lignes | 3 colonnes | UTF-8");
    csv.language = Language{MAKELANGID(LANG_GERMAN, SUBLANG_GERMAN)};
    CHECK(take(csv.handler->read_properties(csv)).comment == L"2 lines | 3 columns | UTF-8");
    auto single = open(".py", bytes("text"));
    single.language = take(Language::parse("en"));
    CHECK(take(single.handler->read_properties(single)).comment == L"1 line | UTF-8");
    CHECK(check(".txt", bytes("# Notes\r\ntext")).encoding == L"UTF-8");
    CHECK(check(".tsv", bytes("\xff\xfe" "a\0\t\0b\0"sv)).encoding == L"UTF-16LE");
}

EVE_TEST(text_decodes_every_encoding) {
    std::wstring encoding;
    // mstsc writes .rdp files as UTF-16LE with a byte order mark.
    CHECK(modelText(".rdp", utf16(u"full address:s:h\u00f4te\nusername:s:alice\n", true), &encoding) ==
              L"full address:s:h\u00f4te\nusername:s:alice\n" && encoding == L"UTF-16LE");
    CHECK(modelText(".c", bytes("h\xc3\xa9llo w\xc3\xb6rld\n"), &encoding) == L"h\u00e9llo w\u00f6rld\n" && encoding == L"UTF-8");
    CHECK(modelText(".c", bytes("\xef\xbb\xbf" "hello\n"), &encoding) == L"hello\n" && encoding == L"UTF-8 BOM");
    CHECK(modelText(".c", utf16(u"h\u00e9llo\n", true), &encoding) == L"h\u00e9llo\n" && encoding == L"UTF-16LE");
    CHECK(modelText(".c", utf16(u"h\u00e9llo\n", false), &encoding) == L"h\u00e9llo\n" && encoding == L"UTF-16BE");
    CHECK(modelText(".c", bytes("caf\xe9 cr\xe8me\n"), &encoding) == L"caf\u00e9 cr\u00e8me\n" && encoding == L"Latin-1");
    // Bytes 0x80-0x9f only mean something in Windows-1252.
    CHECK(modelText(".c", bytes("\x93quoted\x94 costs 5\x80\n"), &encoding) == L"\u201cquoted\u201d costs 5\u20ac\n" &&
          encoding == L"Windows-1252");
    // A stray byte inside otherwise valid UTF-8 keeps the file UTF-8 with a replacement character.
    const auto lossy = modelText(".c", bytes("\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xae\xe3\x83\x86\xe3\x82\xb9\xe3\x83\x88 "
                                            "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xff end\n"), &encoding);
    CHECK(encoding == L"UTF-8" && lossy.contains(L'\ufffd') && lossy.contains(L"\u65e5\u672c\u8a9e"));
    // A UTF-16 surrogate pair survives.
    CHECK(modelText(".c", utf16(u"\U0001f600 ok\n", true)) == L"\U0001f600 ok\n");
    // The same text in every encoding gives the same line count.
    for (const auto& data : {buffer("a\nb\nc\n"), utf16(u"a\nb\nc\n", true), utf16(u"a\nb\nc\n", false),
                             buffer("\xef\xbb\xbf" "a\nb\nc\n")}) {
        auto doc = openEnglish(".c", data);
        CHECK(take(doc.handler->read_properties(doc)).lines == 3);
    }
}

EVE_TEST(text_line_terminators) {
    struct Case {
        std::string_view data;
        size_t lines;
    };
    const Case cases[]{{"a\nb\nc", 3},     {"a\r\nb\r\nc\r\n", 3}, {"a\rb\rc\r", 3}, {"a\r\nb\rc\nd", 4},
                       {"a\n\n\nb", 4},    {"\n", 1},              {"a\n", 1},       {"\r\n\r\n", 2},
                       {"x", 1},           {"\r", 1},              {"a\r\r\nb", 3}};
    for (const auto& [data, lines] : cases) {
        auto doc = openEnglish(".c", bytes(data));
        const auto properties = take(doc.handler->read_properties(doc));
        CHECK(properties.lines == lines);
        const auto model = take(txt::load(doc, true));
        CHECK(model->lines.size() == lines);
    }
    auto doc = openEnglish(".c", bytes("one\r\ntwo\rthree\nfour"));
    const auto model = take(txt::load(doc, true));
    CHECK(model->line(0) == L"one" && model->line(1) == L"two" && model->line(2) == L"three" &&
          model->line(3) == L"four" && model->line(4).empty());
}

EVE_TEST(text_tabs_and_control_characters) {
    txt::Shown shown;
    std::vector<syntax::Span> spans{{2, 1, Kind::keyword}};   // the "b" of "a<tab>b"
    txt::show(L"a\tb", spans, shown);
    CHECK(shown.view == L"a   b");
    CHECK(spans.size() == 1 && spans[0].start == 4 && spans[0].length == 1);

    spans.clear();
    txt::show(L"ab\tc\t\td", spans, shown);
    CHECK(shown.view == L"ab  c       d");   // tab stops every 4 columns

    spans = {{1, 1, Kind::string}};
    txt::show(L"a\x01" L"b\u202e" L"c\x7f", spans, shown);
    CHECK(shown.view == L"a\u00b7b\u00b7c\u00b7");
    CHECK(spans.size() == 1 && spans[0].start == 1 && spans[0].length == 1);

    spans.clear();
    const std::wstring long_line(900, L'x');
    txt::show(long_line, spans, shown);
    CHECK(shown.view.size() == txt::columnLimit);

    spans = {{0, 5, Kind::comment}};
    txt::show(L"\t\t\t\t\t", spans, shown);   // a span over tabs grows with them
    CHECK(shown.view.size() == 5 * 4 && spans.size() == 1 && spans[0].length == 5 * 4);

    auto doc = openEnglish(".c", bytes("\tint\tx;\t// tab\n\t\treturn 0;\n"));
    const auto properties = take(doc.handler->read_properties(doc));
    CHECK(properties.lines == 2);
    validate(take(doc.handler->render_preview(doc, 200)), 200);
}

EVE_TEST(text_probe_rejects_binary_content) {
    const auto& handler = codeText();
    Buffer nul(200, static_cast<std::byte>('a'));
    nul[100] = std::byte{0};
    CHECK(!handler.probe(".c", nul));
    CHECK(!handler.probe(".c", {}));
    const auto png = buffer("\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR\x00\x00\x01\x00\x00\x00\x01\x00\x08\x06"sv);
    for (const auto ext : {".c", ".json", ".py", ".md", ".css", ".csv", ".diff", ".srt", ".lrc"})
        CHECK(!handler.probe(ext, png));
    CHECK(!HandlerRegistry{}.open(".c", take(IByteStream::fromMemory(nul))));
    CHECK(!HandlerRegistry{}.open(".json", take(IByteStream::fromMemory(png))));

    // More than 5 % control characters is binary for any extension; up to 5 % is still text.
    CHECK(!handler.probe(".c", bytes(noisy(1000, 10))));
    CHECK(handler.probe(".c", bytes(noisy(1000, 40))));
    // Bytes that are neither UTF-8 nor mostly ASCII are rejected too.
    std::string highs(1000, 'a');
    for (size_t i = 0; i < highs.size(); i += 2) highs[i] = static_cast<char>(0x80 + (i % 0x7f));
    CHECK(!handler.probe(".c", bytes(highs)));

    // Extensions shared with binary formats use a stricter limit (1 %) so Explorer keeps its default for them.
    for (const auto ext : {".s", ".cfg", ".conf", ".vert", ".frag", ".comp", ".ml", ".r", ".fs", ".mk"}) {
        CHECK(handler.probe(ext, bytes("plain text\nsecond line\n")));
        CHECK(handler.probe(ext, bytes(noisy(1000, 200))));
        CHECK(!handler.probe(ext, bytes(noisy(1000, 33))));
        CHECK(!handler.probe(ext, nul));
        std::string some(1000, 'a');
        for (size_t i = 0; i < 150; ++i) some[i * 6] = static_cast<char>(0xc0 + i % 9);
        CHECK(!handler.probe(ext, bytes(some)));
        CHECK(handler.probe(".c", bytes(some)));   // the same Latin-1 looking text is fine elsewhere
    }
    // Lookalikes of binary formats: a compiled shader, an OCaml bytecode file and a Windows resource.
    CHECK(!handler.probe(".frag", buffer("DXBC\x00\x00\x00\x00\x01\x02\x03\x04"sv)));
    CHECK(!handler.probe(".ml", buffer("Caml1999X031\x00\x00\x01\x02"sv)));
    CHECK(!handler.probe(".cfg", buffer("\x00\x00\x00\x00\x20\x00\x00\x00\xff\xff\x00\x00"sv)));
}

EVE_TEST(text_probe_handles_utf16_and_subtitle_probes) {
    const auto& handler = codeText();
    CHECK(handler.probe(".c", utf16(u"int x;\n", true)));
    CHECK(handler.probe(".c", utf16(u"int x;\n", false)));
    auto odd = utf16(u"int x;\n", true);
    odd.pop_back();
    CHECK(!handler.probe(".c", odd));                                      // half a UTF-16 unit
    CHECK(!handler.probe(".c", buffer("\xff\xfe\x00\x00" "a\0\0\0"sv)));   // UTF-32LE is not supported
    // VobSub ships as binary .sub next to an .idx: only text subtitles are accepted.
    CHECK(!handler.probe(".sub", vobSub()));
    CHECK(!HandlerRegistry{}.open(".sub", take(IByteStream::fromMemory(vobSub()))));
    CHECK(!handler.probe(".sub", bytes("just some prose\nwith two lines\n")));
    for (const auto text : {"{1}{25}Hello\n", "[10][30]Hello\n", "00:00:01.00,00:00:02.00\nHi\n",
                            "1\n00:00:01,000 --> 00:00:02,000\nHi\n", "[INFORMATION]\n[TITLE]x\n"})
        CHECK(handler.probe(".sub", bytes(text)));
    CHECK(handler.probe(".sub", utf16(u"{1}{25}Hello\n", true)));
    // Other extensions do not need a subtitle shape.
    CHECK(handler.probe(".srt", bytes("just some prose\n")));
}

EVE_TEST(text_invalid_input_fails_gracefully) {
    // Unreadable content never crashes; it is refused or drawn with replacement characters.
    std::string garbage;
    for (int i = 0; i < 4000; ++i) garbage += static_cast<char>(i * 37 % 127 + (i % 11 == 0 ? 0x80 : 1));
    for (const auto ext : {".c", ".md", ".json", ".csv", ".diff", ".srt", ".ass", ".lrc", ".s"}) {
        auto stream = take(IByteStream::fromMemory(bytes(garbage)));
        auto doc = HandlerRegistry{}.open(ext, stream);
        if (!doc) continue;
        (void)doc->handler->read_properties(*doc);
        (void)doc->handler->render_thumbnail(*doc, 64);
        (void)doc->handler->render_preview(*doc, 160);
    }
    // A UTF-16 file full of control characters is binary even though it has no NUL bytes in its first units.
    std::u16string controls(400, u'\x02');
    const auto doc = HandlerRegistry{}.open(".c", take(IByteStream::fromMemory(utf16(controls, true))));
    if (doc) CHECK(!doc->handler->read_properties(*doc));
    // Lone surrogates and reversed pairs must not break the renderer.
    auto lone = openEnglish(".c", utf16(u"a\xd800 b\xdc00\xd800 c\n", true));
    validate(take(lone.handler->render_preview(lone, 160)), 160);
}

EVE_TEST(text_french_labels) {
    auto code = openFrench(".c", bytes("int a;\nint b;\nint c;\n"));
    CHECK(take(code.handler->read_properties(code)).comment == L"3 lignes | UTF-8");
    auto one = openFrench(".py", bytes("x = 1"));
    CHECK(take(one.handler->read_properties(one)).comment == L"1 ligne | UTF-8");
    auto table = openFrench(".csv", bytes("a,b\n1,2\n"));
    const auto columns = take(table.handler->read_properties(table));
    CHECK(columns.comment == L"2 lignes | 2 colonnes | UTF-8" && columns.columns == 2);
    auto english = openEnglish(".csv", bytes("a,b\n1,2\n"));
    CHECK(take(english.handler->read_properties(english)).comment == L"2 lines | 2 columns | UTF-8");
    // Failures are translated by the shell through the same table.
    bool found = false;
    for (const auto& [key, value] : Language::translations()) {
        if (key != L"Cannot draw the text preview") continue;
        found = true;
        CHECK(!value.empty() && value != key);
    }
    CHECK(found);
    const auto french = take(Language::parse("fr"));
    for (const auto label : {L"First 2 MiB shown", L"Files changed", L"file changed", L"files changed", L"Additions",
                             L"Deletions", L"Cues", L"cue", L"cues", L"Total duration", L"Subtitle format"})
        CHECK(french.text(label) != label);
}

EVE_TEST(text_fuzz_every_family) {
    for (const auto& [ext, text] : samples) fuzz(ext, bytes(text), 16);
    const auto wide = utf16(u"int main() {\n\treturn 0;\n}\n", true);
    fuzz(".c", wide, 24);
    fuzz(".csv", bytes("name;qty;price\n\"a;b\";1;2.5\nc;2;3\n"), 24);
    fuzz(".tsv", bytes("a\tb\tc\n1\t2\t3\n"), 24);
    fuzz(".md", bytes("# T\n\n```py\ndef f(): pass\n```\n\n- a\n- b\n"), 24);
    fuzz(".diff", bytes("diff --git a/x b/x\nindex 1..2 100644\n--- a/x\n+++ b/x\n@@ -1,3 +1,3 @@\n a\n-b\n+c\n d\n"
                        "\\ No newline at end of file\n"), 48);
    fuzz(".patch", bytes("From 0123456789012345678901234567890123456789 Mon Sep 17 00:00:00 2001\nSubject: [PATCH] x\n\n---\n"
                         " x | 2 +-\n\ndiff --git a/x b/x\n--- a/x\n+++ b/x\n@@@ -1,2 -1,2 +1,2 @@@\n  a\n- b\n++c\n-- \n2.4\n"), 48);
    fuzz(".srt", bytes("1\n00:00:01,000 --> 00:00:02,500\n<i>Hi</i>\n\n2\n00:00:03,000 --> 00:00:04,000\n{\\an8}Bye\n"), 48);
    fuzz(".vtt", bytes("WEBVTT\n\nNOTE x\n\n00:01.000 --> 00:02.000 align:start\n<v A>Hi\n"), 48);
    fuzz(".ass", bytes(sampleOf(".ass")), 48);
    fuzz(".sub", bytes("{1}{1}23.976\n{24}{72}Hello|world\n{100}{150}{y:i}Bye\n"), 48);
    fuzz(".lrc", bytes("[ti:T]\n[offset:200]\n[00:01.00][00:05.00]<00:01.10>Hi <00:01.50>you\n[00:09.00]Bye\n"), 48);
}
