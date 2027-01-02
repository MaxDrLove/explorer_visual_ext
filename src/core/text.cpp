#include "txt_diff.h"
#include "txt_subs.h"

namespace eve {
namespace {
using namespace txt;

template<class Body>
auto guarded(Body&& body) -> decltype(body()) try {
    return body();
} catch (const wil::ResultException& e) {
    return fail("Cannot draw the text preview", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory while drawing", E_OUTOFMEMORY);
}

Result<PreviewPage> draw(const Document& doc, UINT side, size_t first, bool preview) {
    auto model = load(doc, preview);
    if (!model) return std::unexpected(model.error());
    const Model& text = **model;
    if (text.table.delimiter) return tablePage(doc, text, side, first, preview);
    if (const auto diff = diffOf(text)) return diffPage(doc, text, *diff, side, first, preview);
    if (const auto subs = subsOf(text)) return subsPage(doc, text, *subs, side, first, preview);
    return codePage(doc, text, side, first, preview);
}

class CodeTextHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "CodeTextHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override {
        static constexpr std::string_view list[]{".json",".jsonl",".yaml",".yml",".toml",".env",
            ".csv",".tsv",".sql",".c",".cpp",".cc",".h",".hpp",".rs",".py",".js",".ts",".tsx",".cs",
            ".go",".java",".ps1",".sh",".bat",".cmake",".srt",".vtt",
            ".webmanifest",".jsonc",".json5",".topojson",".ndjson",".jsonld",
            ".cjs",".mjs",".jsx",".mts",".cts",".css",".scss",".sass",".less",".vue",".svelte",".astro",
            ".xaml",".csproj",".vbproj",".fsproj",".vcxproj",".props",".targets",".resx",".xsd",".xsl",".xslt",
            ".plist",".rss",".atom",
            ".cfg",".conf",".properties",".editorconfig",".gitignore",".gitattributes",".gitmodules",
            ".dockerignore",".npmrc",".envrc",".reg",".desktop",".ics",".rdp",".txt",".ini",
            ".tf",".tfvars",".hcl",".nix",".gradle",".mk",".dockerfile",
            ".cxx",".hh",".hxx",".inl",".ipp",".ino",".kt",".kts",".swift",".scala",".sbt",".dart",".groovy",
            ".rb",".rbw",".ru",".rake",".gemspec",".podspec",".rbi",".jbuilder",".thor",".erb",".php",".pl",".pm",".lua",".r",".jl",".hs",".ex",".exs",".erl",".hrl",
            ".clj",".cljs",".cljc",".edn",".lisp",".el",".scm",".rkt",".fs",".fsx",".fsi",".ml",".mli",
            ".vb",".vbs",".zig",".nim",".gd",".proto",".graphql",".gql",".glsl",".hlsl",".wgsl",".frag",
            ".vert",".comp",".fx",".asm",".nasm",
            ".tex",".latex",".sty",".cls",".bib",".rst",".adoc",".asciidoc",".mdx",".diff",".patch",
            ".zsh",".bash",".ksh",".cmd",".psm1",".psd1",".pyw",".pyi",
            ".s",".prisma",".metal",".cu",".cuh",".org",".fish",".ass",".ssa",".sub",".lrc",
            ".es6",".gs",".code-workspace",".sublime-project",".sublime-settings",".babelrc",".eslintrc",".swcrc",".avsc",".arb",
            ".tfstate",".jsonnet",".libsonnet",".cue",".ron",".hjson",".kdl",".bicep",".rego",
            ".prettierrc",".stylelintrc",".clang-format",".clang-tidy",".yamllint",".sublime-syntax",
            ".bzl",".bazel",".star",".wsgi",".pyx",".pxd",".gyp",".gypi",".gn",".gni",
            ".cr",".bashrc",".zshrc",".bash_profile",".zprofile",".zshenv",".profile",".bash_aliases",".command",
            ".url",".hgrc",".pylintrc",".flake8",".pypirc",".wgetrc",".curlrc",".service",".socket",".timer",".sln",
            ".config",".jsp",".asp",".aspx",".ascx",".master",".cshtml",".vbhtml",".razor",".phtml",".hbs",".handlebars",
            ".mustache",".twig",".liquid",".njk",".jinja",".jinja2",".j2",".ejs",".tpl",".ftl",".wsdl",".xib",".storyboard",
            ".nuspec",".opml",".rdf",".owl",".xliff",".xlf",".slnx",".manifest",".appxmanifest",".vsixmanifest",".wxs",".wxi",
            ".wixproj",".proj",".ruleset",".pubxml",".natvis",".vsct",".vstemplate",".dgml",".edmx",".wsf",".hta",".ps1xml",
            ".psc1",".fodt",".fods",".fodp",".fodg",".eex",".heex",".leex",".drawio",
            ".pcss",".postcss",
            ".c++",".h++",".cppm",".ixx",".tpp",".tcc",".txx",".rc",".rc2",".idl",".odl",".csx",".cake",".bas",".vba",
            ".luau",".rockspec",".phps",".php5",".php7",".pod",".psgi",".plx",
            ".psql",".pgsql",".plsql",".tsql",".hql",".cql",".ddl",".dml",
            ".geom",".tesc",".tese",".compute",".fsh",".vsh",".glslf",".glslv",".cginc",".hlsli",".shader",".usf",".ush",
            ".lsp",".fnl",".elm",".purs",
            ".coffee",".litcoffee",".v",".sv",".svh",".vh",".sol",".f90",".f95",".f03",".f08",".f",".for",".fpp",
            ".pas",".dpr",".lpr",".ada",".adb",".ads",".vhd",".vhdl",".tcl",".tk",".awk",
            ".xmp",".aae",".entitlements",".xcscheme",".stringsdict",".tmlanguage",".tmtheme",".tmsnippet",".tmpreferences",
            ".msc",".cdxml",".runsettings",".testsettings",".vssettings",".vcproj",".sqlproj",".shproj",".pyproj",".njsproj",
            ".jsproj",".wapproj",".qrc",".ui",".iml",".ipr",".classpath",".admx",".adml",".mjml",".gml",".osm",".tcx",".xspf",
            ".opf",".ncx",".musicxml",".ttml",".dfxp",".smi",".sami",".vsconfig",".asmdef",".uproject",".uplugin",
            ".adm",".pkgdef",".pls",".tscn",".tres",".inf",".gitconfig",".npmignore",".prettierignore",".eslintignore",".nvmrc",
            ".tool-versions",".mailmap",".browserslistrc",".yarnrc",".htaccess",".m3u",".m3u8",".http",".rest",".pro",".pri",
            ".po",".pot",".csh",".tcsh",".mof",".scad",".vala",".vapi",".gvy",".gsh",".raku",".rakumod",".p6",".nims",".nimble",
            ".idr",".agda",".lean",".sml",".wat",".wast",".thrift",".fbs",".avdl",".smithy",".gdshader",".qml",".pssc",".psrc",
            ".dtx",".bbl",".ltx",".pbxproj",".xcconfig",".strings",".textile",".wiki",".creole",".mediawiki",".ris",".nbib",
            ".enw",".sbv",".applescript",".ahk",".au3",".vim",".vimrc",".haml",".slim",".pug",".jade",".marko",".tmpl",".gotmpl",
            ".pov",
            ".nfo",".diz",".1st",".vcf",".vcs",".eml"};
        return list;
    }
    bool probe(std::string_view extension, Bytes data) const override { return acceptable(extension, data); }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        return guarded([&]() -> Result<Bitmap> {
            auto page = draw(doc, side, 0, false);
            if (!page) return std::unexpected(page.error());
            return std::move(page->bitmap);
        });
    }
    Result<Bitmap> render_preview(const Document& doc, UINT side) const override {
        return guarded([&]() -> Result<Bitmap> {
            auto page = draw(doc, side, 0, true);
            if (!page) return std::unexpected(page.error());
            return std::move(page->bitmap);
        });
    }
    Result<PreviewPage> render_preview_page(const Document& doc, UINT side, size_t first) const override {
        return guarded([&] { return draw(doc, side, first, true); });
    }
    Result<std::wstring> extract_text(const Document& doc) const override {
        return guarded([&]() -> Result<std::wstring> {
            auto model = load(doc, true);
            if (!model) return std::unexpected(model.error());
            const Model& text = **model;
            if (text.truncated) return fail("Only the start of this file is shown", HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE));
            std::wstring out;
            out.reserve(text.text.size() + text.lines.size());
            for (size_t i = 0; i < text.lines.size(); ++i) {
                if (i) out += L"\r\n";
                out += text.line(i);
            }
            std::erase(out, L'\0');   // a NUL would end the text for most programs that paste it
            return out;
        });
    }
    Result<Properties> read_properties(const Document& doc) const override {
        return guarded([&]() -> Result<Properties> {
            auto model = load(doc, true);
            if (!model) return std::unexpected(model.error());
            const Model& text = **model;
            const size_t n = text.lines.size(), columns = text.table.columns;
            const auto diff = diffOf(text);
            std::shared_ptr<const Subs> subs;
            if (!diff) subs = subsOf(text);
            std::wstring summary;
            if (diff) {
                summary = diffSummary(doc, *diff);
            } else if (subs) {
                summary = subsSummary(doc, *subs);
            } else {
                summary = std::format(L"{} {}", n, doc.language.text(n == 1 ? L"line" : L"lines"));
                if (columns)
                    summary += std::format(L" | {} {}", columns, doc.language.text(columns == 1 ? L"column" : L"columns"));
            }
            Properties p{.comment = summary + L" | " + text.encoding,
                         .lines = n, .columns = columns, .encoding = text.encoding};
            if (diff) diffDetails(doc, *diff, p);
            if (subs) subsDetails(doc, *subs, p);
            if (text.truncated) {
                const std::wstring note(doc.language.text(L"First 2 MiB shown"));
                p.comment += L" | " + note;
                p.details.emplace_back(std::wstring(doc.language.text(L"Note")), note);
            }
            return p;
        });
    }
};
}
const IFormatHandler& codeText() { static CodeTextHandler h; return h; }
}
