#include "graphics.h"
#include <cwctype>

namespace eve {
namespace {
constexpr UINT iconSizes[]{16, 24, 32, 48, 64, 128, 256};

wil::com_ptr<ID2D1PathGeometry> polygon(ID2D1Factory* factory, std::initializer_list<D2D1_POINT_2F> points) {
    wil::com_ptr<ID2D1PathGeometry> path;
    THROW_IF_FAILED(factory->CreatePathGeometry(path.put()));
    wil::com_ptr<ID2D1GeometrySink> sink;
    THROW_IF_FAILED(path->Open(sink.put()));
    bool first = true;
    for (const auto& p : points) {
        if (first) sink->BeginFigure(p, D2D1_FIGURE_BEGIN_FILLED);
        else sink->AddLine(p);
        first = false;
    }
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    THROW_IF_FAILED(sink->Close());
    return path;
}
// ICO frames up to 32 px use classic 32-bit DIBs (most compatible); larger ones are PNG.
Buffer dibFrame(const Bitmap& icon) {
    const UINT w = icon.width, h = icon.height;
    const size_t maskStride = ((w + 31) / 32) * 4;
    Buffer out(sizeof(BITMAPINFOHEADER) + size_t(w) * h * 4 + maskStride * h);
    const BITMAPINFOHEADER header{.biSize = sizeof(BITMAPINFOHEADER), .biWidth = static_cast<LONG>(w),
        .biHeight = static_cast<LONG>(h * 2), .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB,
        .biSizeImage = static_cast<DWORD>(size_t(w) * h * 4 + maskStride * h)};
    memcpy(out.data(), &header, sizeof(header));
    auto* pixels = reinterpret_cast<BYTE*>(out.data()) + sizeof(header);
    for (UINT y = 0; y < h; ++y) for (UINT x = 0; x < w; ++x) {
        const BYTE* src = icon.bits + 4 * (size_t(y) * w + x);
        BYTE* dst = pixels + 4 * (size_t(h - 1 - y) * w + x);
        const unsigned alpha = src[3];
        for (int c = 0; c < 3; ++c)
            dst[c] = alpha ? static_cast<BYTE>(std::min(255u, (src[c] * 255u + alpha / 2) / alpha)) : 0;
        dst[3] = static_cast<BYTE>(alpha);
    }
    return out;
}
void put(Buffer& b, size_t at, uint32_t value, size_t n) {
    for (size_t i = 0; i < n; ++i) b[at + i] = static_cast<std::byte>((value >> (8 * i)) & 255);
}
}

Bitmap typeIcon(std::wstring_view label, UINT rgb, UINT side) {
    Canvas canvas(side);
    auto& target = *canvas.target;
    auto& brush = *canvas.brush;
    const float s = static_cast<float>(side);
    const float stroke = std::max(1.f, s / 64);
    auto color = [&](UINT c) { brush.SetColor(D2D1::ColorF(c)); };
    const float left = s * .17f, right = s * .83f, top = s * .04f, bottom = s * .96f, fold = s * .24f;
    const auto page = polygon(canvas.factory.get(),
        {{left, top}, {right - fold, top}, {right, top + fold}, {right, bottom}, {left, bottom}});
    color(0xf7f9fc);
    target.FillGeometry(page.get(), &brush);
    color(0x8d9bb0);
    target.DrawGeometry(page.get(), &brush, stroke);
    const auto corner = polygon(canvas.factory.get(),
        {{right - fold, top}, {right - fold, top + fold}, {right, top + fold}});
    color(0xdde4ee);
    target.FillGeometry(corner.get(), &brush);
    color(0x8d9bb0);
    target.DrawGeometry(corner.get(), &brush, stroke);

    const float bandHeight = s * (side < 48 ? .34f : .28f), bandTop = s * (side < 48 ? .42f : .46f);
    const D2D1_RECT_F band{s * .03f, bandTop, s * .97f, bandTop + bandHeight};
    if (side >= 48) {
        color(0xc9d2de);
        const float thickness = std::max(1.f, s / 40);
        for (const float y : {.33f, .39f, .85f})
            target.FillRectangle({left + s * .08f, s * y, right - s * .08f, s * y + thickness}, &brush);
    }
    color(rgb);
    target.FillRectangle(band, &brush);

    // Long labels (WEBMANIFEST, EDITORCONFIG, ...) are cut to what still reaches a readable font size.
    constexpr float minFont = 5.5f, glyphWidth = .72f;
    const auto fit = static_cast<size_t>(s * .86f / (glyphWidth * minFont));
    if (label.size() > fit && fit >= 3) label = label.substr(0, fit);
    const auto n = static_cast<float>(label.size());
    const float font = n ? std::min(bandHeight * .62f, s * .86f / (glyphWidth * n)) : 0.f;
    if (side >= 32 && font >= minFont) {
        wil::com_ptr<IDWriteFactory> dwrite;
        THROW_IF_FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(dwrite.put())));
        wil::com_ptr<IDWriteTextFormat> format;
        THROW_IF_FAILED(dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, font, L"en-us", format.put()));
        THROW_IF_FAILED(format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER));
        THROW_IF_FAILED(format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
        THROW_IF_FAILED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
        target.SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        color(0xffffff);
        target.DrawText(label.data(), static_cast<UINT32>(label.size()), format.get(), band, &brush);
    }
    return canvas.finish();
}

Buffer icoFile(std::wstring_view label, UINT rgb) {
    struct Frame { UINT side; Buffer data; };
    std::vector<Frame> frames;
    for (const auto side : iconSizes) {
        const auto icon = typeIcon(label, rgb, side);
        frames.push_back({side, side >= 48 ? pngBytes(icon) : dibFrame(icon)});
    }
    Buffer out(6 + 16 * frames.size());
    put(out, 2, 1, 2);
    put(out, 4, static_cast<uint32_t>(frames.size()), 2);
    size_t offset = out.size();
    for (size_t i = 0; i < frames.size(); ++i) {
        const size_t entry = 6 + 16 * i;
        const auto dimension = frames[i].side == 256 ? 0u : frames[i].side;
        put(out, entry, dimension, 1);
        put(out, entry + 1, dimension, 1);
        put(out, entry + 4, 1, 2);
        put(out, entry + 6, 32, 2);
        put(out, entry + 8, static_cast<uint32_t>(frames[i].data.size()), 4);
        put(out, entry + 12, static_cast<uint32_t>(offset), 4);
        offset += frames[i].data.size();
    }
    for (const auto& frame : frames) out.insert(out.end(), frame.data.begin(), frame.data.end());
    return out;
}

std::wstring iconLabel(std::string_view extension) {
    std::wstring label;
    for (const char c : extension.substr(extension.starts_with('.') ? 1 : 0))
        label += static_cast<wchar_t>(towupper(static_cast<unsigned char>(c)));
    return label;
}

UINT iconColor(std::string_view handler, std::string_view extension) {
    if (handler == "VectorSvgHandler") return 0xf0821e;
    if (handler == "RasterExtHandler" || handler == "SystemCodecHandler" || handler == "RasterExtraHandler" ||
        handler == "ZipImageHandler" || handler == "BinaryThumbHandler" || handler == "PaintAppHandler" ||
        handler == "PostScriptHandler")
        return 0x7b4ed8;
    if (handler == "RawExifHandler") return 0x0f9d8a;
    if (handler == "Model3DHandler" || handler == "Model3DExtraHandler" || handler == "SceneGraphHandler" ||
        handler == "CadToolpathHandler")
        return 0x2e9e4f;
    if (handler == "ArchiveListHandler" || handler == "PackedArchiveHandler" || handler == "CompressedStreamHandler")
        return 0xd69e2e;
    if (handler == "ComicBookHandler") return 0xd9485f;
    if (handler == "BookDocumentHandler") {
        // LibreOffice's four apps keep their own colours; e-books share one.
        if (extension == ".odt" || extension == ".ott" || extension == ".odm") return 0x2a6099;
        if (extension == ".ods" || extension == ".ots") return 0x18a303;
        if (extension == ".odp" || extension == ".otp") return 0xd15c1b;
        if (extension == ".odg" || extension == ".otg") return 0xbf8a00;
        return 0x3b7dd8;
    }
    if (handler == "OfficeDocumentHandler") return extension.starts_with(".d") ? 0x2b579a : 0xd24726;   // Word blue, PowerPoint red
    if (handler == "GoogleDocumentHandler") {
        if (extension == ".gsheet" || extension == ".gtable") return 0x0f9d58;
        if (extension == ".gslides") return 0xf4b400;
        if (extension == ".gdraw" || extension == ".gmap" || extension == ".gjam") return 0xdb4437;
        if (extension == ".gform") return 0x7248b9;
        return 0x4285f4;
    }
    if (handler == "SketchUpHandler") return 0xd9402f;
    if (handler == "MediaHandler") return 0xa23fd0;
    if (handler == "PaletteHandler") return 0xe0559a;
    if (handler == "FontFileHandler") return 0x5c6bc0;
    if (handler == "DataFileHandler") return 0x00897b;
    if (handler == "StructuredDocHandler") return 0xc08a00;
    if (handler == "IconFileHandler") return 0x1e88e5;
    if (handler == "SpreadsheetHandler") return 0x217346;   // Excel green
    if (handler == "HelpFileHandler") return 0x0b6fb8;
    const std::string key = " " + std::string(extension) + " ";
    const auto among = [&](std::string_view list) { return list.contains(key); };
    if (among(" .json .jsonl .ndjson .jsonc .json5 .geojson .topojson .webmanifest .har .jsonld .ipynb .yaml .yml "
              ".toml .csv .tsv .xaml .csproj .vbproj .fsproj .vcxproj .props .targets .resx .xsd .xsl .xslt .plist "
              ".rss .atom .kml .gpx .ics .reg .code-workspace .sublime-project .sublime-settings .babelrc .eslintrc "
              ".swcrc .avsc .arb .tfstate .jsonnet .libsonnet .cue .ron .hjson .kdl .config .manifest .wsdl .xib "
              ".storyboard .nuspec .opml .rdf .owl .xliff .xlf .slnx .appxmanifest .vsixmanifest .wxs .wxi .wixproj "
              ".proj .ruleset .pubxml .natvis .vsct .vstemplate .dgml .edmx .ps1xml .psc1 .drawio .fodt .fods .fodp "
              ".fodg .xmp .aae .entitlements .xcscheme .stringsdict .tmlanguage .tmtheme .tmsnippet .tmpreferences .msc "
              ".cdxml .runsettings .testsettings .vssettings .vcproj .sqlproj .shproj .pyproj .njsproj .jsproj .wapproj "
              ".qrc .ui .iml .ipr .classpath .admx .adml .mjml .gml .osm .tcx .xspf .opf .ncx .musicxml .ttml .dfxp .smi "
              ".sami .vsconfig .asmdef .uproject .uplugin "))
        return 0xc08a00;
    if (among(" .css .scss .sass .less .vue .svelte .astro .js .jsx .mjs .cjs .ts .tsx .mts .cts .pcss .postcss .es6 "
              ".gs .coffee .litcoffee .jsp .asp .aspx .ascx .master .cshtml .vbhtml .razor .phtml .hbs .handlebars "
              ".mustache .twig .liquid .njk .jinja .jinja2 .j2 .ejs .tpl .ftl .eex .heex .leex .wsf .hta .xhtml .xht "))
        return 0xe4572e;
    if (among(" .sh .bash .zsh .ksh .envrc .ps1 .psm1 .psd1 .bat .cmd .vbs .fish .bashrc .zshrc .bash_profile "
              ".zprofile .zshenv .profile .bash_aliases .command .awk .tcl .tk .csh .tcsh .pssc .psrc .ahk .au3 "
              ".applescript "))
        return 0x4b5563;
    if (among(" .md .markdown .mdx .rst .adoc .asciidoc .tex .latex .sty .cls .bib .srt .vtt .mdown .mkd .mkdn .mdwn "
              ".rmd .qmd .nfo .diz .1st .eml .vcf .vcs .textile .wiki .creole .mediawiki .ris .nbib .enw .sbv .dtx "
              ".bbl .ltx "))
        return 0x2f6fdb;
    if (among(" .cfg .conf .properties .editorconfig .gitignore .gitattributes .gitmodules .dockerignore .npmrc "
              ".env .desktop .tf .tfvars .hcl .nix .gradle .mk .dockerfile .cmake .hgrc .pylintrc .flake8 .pypirc "
              ".wgetrc .curlrc .service .socket .timer .sln .url .prettierrc .stylelintrc .clang-format .clang-tidy "
              ".yamllint .sublime-syntax .bicep .rego .bzl .bazel .star .gyp .gypi .gn .gni .adm .pkgdef .pls .tscn "
              ".tres .inf .gitconfig .npmignore .prettierignore .eslintignore .nvmrc .tool-versions .mailmap "
              ".browserslistrc .yarnrc .htaccess .m3u .m3u8 .pro .pri .po .pot .pbxproj .xcconfig .strings .http .rest "))
        return 0x6b7a8c;
    if (among(" .diff .patch ")) return 0x2e9e4f;
    return 0x4f5bd5;
}

// The badge is composited over the thumbnail (premultiplied "over"), so it works for any provider.
void stampBadge(Bitmap& base, const Document& doc) {
    const UINT shortest = std::min(base.width, base.height);
    if (shortest < 48 || doc.extension.size() < 2) return;
    const UINT side = std::clamp<UINT>(static_cast<UINT>(static_cast<float>(shortest) * .36f), 24, 128);
    const UINT margin = std::max(1u, shortest / 48);
    if (base.width < side + margin || base.height < side + margin) return;
    const auto badge = typeIcon(iconLabel(doc.extension), iconColor(doc.handler->name(), doc.extension), side);
    const UINT x0 = base.width - side - margin, y0 = base.height - side - margin;
    for (UINT y = 0; y < side; ++y) for (UINT x = 0; x < side; ++x) {
        const BYTE* src = badge.bits + 4 * (size_t(y) * side + x);
        BYTE* dst = base.bits + 4 * (size_t(y0 + y) * base.width + x0 + x);
        const unsigned keep = 255u - src[3];
        for (int c = 0; c < 4; ++c)
            dst[c] = static_cast<BYTE>(std::min(255u, src[c] + (dst[c] * keep + 127) / 255));
    }
}
}
