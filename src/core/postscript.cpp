#include "archive_tree.h"
#include "card.h"
#include "groups.h"
#include "ps_preview.h"
#include "tools.h"
#include <cmath>

// Owner: RAW/PostScript agent. EPS and Illustrator AI files: the embedded picture (DOS EPS TIFF/WMF, EPSI bitmap,
// XMP thumbnail) when there is one, the document facts in a card otherwise. The PostScript itself is never run.
#if ENABLE_EXTRA_CODECS
namespace eve {
namespace {
using namespace ps;
using Facts = std::vector<std::pair<std::wstring, std::wstring>>;

constexpr int maxAttempts = 3;   // previews tried before the card is shown without a picture

std::shared_ptr<Layout> layoutOf(const Document& doc) {
    if (doc.cache) return std::static_pointer_cast<Layout>(doc.cache);
    raw::Source src(doc);
    auto layout = std::make_shared<Layout>(analyze(src, doc.data));
    doc.cache = layout;
    return layout;
}

// The comments are bytes of an unknown 8-bit encoding; controls and bidi overrides are neutralised.
std::wstring text(std::string_view raw) { return archive::decodeName(raw, 1252); }

std::wstring figure(double value, int decimals = 1) {
    const double scale = std::pow(10.0, decimals);
    return std::format(L"{}", std::round(value * scale) / scale);
}

std::wstring pageSize(const Box& box) {
    const double w = box.width(), h = box.height();
    return std::format(L"{} x {} pt ({} x {} mm)", figure(w), figure(h), figure(w * 25.4 / 72), figure(h * 25.4 / 72));
}

std::wstring previewName(const Preview& p) {
    std::wstring name;
    switch (p.kind) {
    case Kind::tiff: name = L"TIFF"; break;
    case Kind::text: name = L"EPSI"; break;
    case Kind::xmp: name = L"XMP JPEG"; break;
    case Kind::wmf: name = L"WMF"; break;
    }
    if (p.width && p.height) name += std::format(L" {} x {}", p.width, p.height);
    return name;
}

std::wstring previewList(const Layout& layout) {
    std::wstring all;
    for (const auto& p : layout.previews) all += (all.empty() ? L"" : L", ") + previewName(p);
    return all;
}

std::wstring kindName(const Document& doc, const Layout& layout) {
    if (layout.dsc.illustrator || doc.extension == ".ai") return L"Adobe Illustrator";
    return layout.dos || layout.dsc.epsf ? L"Encapsulated PostScript" : L"PostScript";
}

Facts facts(const Document& doc, const Layout& layout, bool withTitle) {
    Facts out;
    const auto add = [&](std::wstring_view label, std::wstring value) {
        if (!value.empty()) out.emplace_back(std::wstring(doc.language.text(label)), std::move(value));
    };
    if (withTitle) add(L"Title", text(layout.title()));
    add(L"Creator", text(layout.creator()));
    add(L"Author", text(layout.dsc.author));
    add(L"Created", text(layout.created()));
    if (const auto& box = layout.dsc.size()) add(L"Page size", pageSize(*box));
    if (const auto& box = layout.dsc.box)
        add(L"Bounding box", std::format(L"{} {} {} {}", figure(box->left, 2), figure(box->bottom, 2),
                                         figure(box->right, 2), figure(box->top, 2)));
    if (layout.dsc.pages) add(L"Pages", std::to_wstring(layout.dsc.pages));
    if (layout.dsc.languageLevel) add(L"Language level", std::to_wstring(layout.dsc.languageLevel));
    add(L"DSC version", text(layout.dsc.version));
    add(L"Preview", previewList(layout));
    return out;
}

wil::com_ptr<IWICBitmapSource> asSource(const Bitmap& bitmap) {
    wil::com_ptr<IWICBitmap> source;
    THROW_IF_FAILED(imaging()->CreateBitmapFromMemory(bitmap.width, bitmap.height, GUID_WICPixelFormat32bppPBGRA,
        bitmap.width * 4, bitmap.width * bitmap.height * 4, bitmap.bits, source.put()));
    return source.query<IWICBitmapSource>();
}

// Renders the card, with the first preview that decodes.
Result<Bitmap> render(const Document& doc, UINT side, bool preview) {
    const auto layout = layoutOf(doc);
    raw::Source src(doc);
    std::optional<Bitmap> picture;
    const UINT wanted = preview ? std::max<UINT>(64, side * 3 / 4) : side;
    int attempts = 0;
    for (const auto index : tryOrder(*layout, wanted)) {
        if (attempts++ == maxAttempts) break;
        if (auto bitmap = load(src, layout->previews[index], wanted)) {
            picture = std::move(*bitmap);
            break;
        }
    }
    CardSpec card;
    if (picture) card.image = asSource(*picture);
    if (preview) {
        card.title = text(layout->title());
        for (auto& [label, value] : facts(doc, *layout, false)) card.rows.push_back({std::move(label), std::move(value)});
        if (!picture)
            card.rows.push_back({std::wstring(doc.language.text(L"Note")), std::wstring(doc.language.text(L"No embedded preview"))});
    }
    return drawCard(doc, side, preview, card);
}

class PostScriptHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "PostScriptHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override { return groups::postScript; }
    bool probe(std::string_view ext, Bytes b) const override {
        if (b.size() < 4) return false;
        if (raw::rd32(b, 0, true) == 0xC6D3D0C5) return true;   // DOS EPS binary header
        const auto s = chars(b);
        if (programStart(s) != s.npos) return true;
        return ext == ".ai" && s.substr(0, 1024).contains("%PDF-");
    }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override try {
        return render(doc, side, false);
    } catch (const wil::ResultException& e) {
        return fail("Cannot draw the document card", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Out of memory while decoding", E_OUTOFMEMORY);
    } catch (...) {
        return fail("Cannot draw the document card", E_FAIL);
    }
    Result<Bitmap> render_preview(const Document& doc, UINT side) const override try {
        return render(doc, side, true);
    } catch (const wil::ResultException& e) {
        return fail("Cannot draw the document card", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Out of memory while decoding", E_OUTOFMEMORY);
    } catch (...) {
        return fail("Cannot draw the document card", E_FAIL);
    }
    Result<Properties> read_properties(const Document& doc) const override try {
        const auto layout = layoutOf(doc);
        Properties p;
        p.comment = kindName(doc, *layout);
        const auto& box = layout->dsc.size();
        if (box) p.comment += std::format(L" | {} x {} pt", figure(box->width()), figure(box->height()));
        if (!layout->dsc.illustrator)
            if (const auto creator = text(layout->creator()); !creator.empty()) p.comment += L" | " + creator;
        if (box) {
            p.width = static_cast<UINT>(std::clamp(std::lround(box->width()), 1l, 100000l));
            p.height = static_cast<UINT>(std::clamp(std::lround(box->height()), 1l, 100000l));
        } else if (const auto best = std::ranges::max_element(layout->previews, {}, &Preview::longest);
                   best != layout->previews.end()) {
            p.width = best->width;
            p.height = best->height;
        }
        p.details = facts(doc, *layout, true);
        if (layout->previews.empty())
            p.details.emplace_back(std::wstring(doc.language.text(L"Note")), std::wstring(doc.language.text(L"No embedded preview")));
        return p;
    } catch (const wil::ResultException& e) {
        return fail("Invalid or unsupported image", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Out of memory while decoding", E_OUTOFMEMORY);
    } catch (...) {
        return fail("Invalid or unsupported image", E_FAIL);
    }
};
}
const IFormatHandler& postScript() { static PostScriptHandler h; return h; }
}
#endif
