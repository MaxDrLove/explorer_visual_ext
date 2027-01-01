#include "doc_common.h"

namespace eve::doc {
namespace {
constexpr UINT canvasSide = 600;
struct Crop { float x, y, w, h; };

// Text and shapes on a square canvas; DirectWrite shrinks text until it fits its box.
class Pen {
public:
    Canvas& canvas;
    wil::com_ptr<IDWriteFactory> factory;
    explicit Pen(Canvas& c) : canvas(c) {
        THROW_IF_FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                            reinterpret_cast<IUnknown**>(factory.put())));
        canvas.target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    }
    void rect(D2D1_RECT_F r, UINT rgb, float alpha = 1.f) {
        canvas.brush->SetColor(D2D1::ColorF(rgb, alpha));
        canvas.target->FillRectangle(r, canvas.brush.get());
    }
    void outline(D2D1_RECT_F r, UINT rgb, float alpha, float width) {
        canvas.brush->SetColor(D2D1::ColorF(rgb, alpha));
        canvas.target->DrawRectangle(r, canvas.brush.get(), width);
    }
    void line(float x0, float y0, float x1, float y1, UINT rgb, float width, float alpha = 1.f) {
        canvas.brush->SetColor(D2D1::ColorF(rgb, alpha));
        canvas.target->DrawLine(D2D1::Point2F(x0, y0), D2D1::Point2F(x1, y1), canvas.brush.get(), width);
    }
    void disc(float x, float y, float radius, UINT rgb, float alpha = 1.f) {
        canvas.brush->SetColor(D2D1::ColorF(rgb, alpha));
        canvas.target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), radius, radius), canvas.brush.get());
    }
    void polygon(std::initializer_list<D2D1_POINT_2F> points, UINT fill, float alpha, UINT stroke = 0, float width = 0) {
        wil::com_ptr<ID2D1PathGeometry> path;
        THROW_IF_FAILED(canvas.factory->CreatePathGeometry(path.put()));
        wil::com_ptr<ID2D1GeometrySink> sink;
        THROW_IF_FAILED(path->Open(sink.put()));
        bool first = true;
        for (const auto& point : points) {
            if (first) sink->BeginFigure(point, D2D1_FIGURE_BEGIN_FILLED);
            else sink->AddLine(point);
            first = false;
        }
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        THROW_IF_FAILED(sink->Close());
        canvas.brush->SetColor(D2D1::ColorF(fill, alpha));
        canvas.target->FillGeometry(path.get(), canvas.brush.get());
        if (width > 0) {
            canvas.brush->SetColor(D2D1::ColorF(stroke, 1.f));
            canvas.target->DrawGeometry(path.get(), canvas.brush.get(), width);
        }
    }
    void text(std::wstring_view s, D2D1_RECT_F box, const wchar_t* family, float size, float smallest,
              DWRITE_FONT_WEIGHT weight, UINT rgb, DWRITE_TEXT_ALIGNMENT align, bool middle = true) {
        s = s.substr(0, 240);
        const float w = box.right - box.left, h = box.bottom - box.top;
        if (s.empty() || w < 8 || h < 8) return;
        wil::com_ptr<IDWriteTextLayout> layout;
        DWRITE_TEXT_METRICS metrics{};
        float unbroken = 0;   // the width below which DirectWrite would split a long word in two
        for (float font = size;; font = std::max(smallest, font - std::max(1.f, font * .07f))) {
            wil::com_ptr<IDWriteTextFormat> format;
            THROW_IF_FAILED(factory->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                                      DWRITE_FONT_STRETCH_NORMAL, font, L"en-us", format.put()));
            THROW_IF_FAILED(format->SetTextAlignment(align));
            THROW_IF_FAILED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP));
            layout.reset();
            THROW_IF_FAILED(factory->CreateTextLayout(s.data(), static_cast<UINT32>(s.size()), format.get(), w, h,
                                                      layout.put()));
            THROW_IF_FAILED(layout->GetMetrics(&metrics));
            THROW_IF_FAILED(layout->DetermineMinWidth(&unbroken));
            if ((metrics.height <= h && metrics.width <= w + .5f && unbroken <= w + .5f) || font <= smallest) break;
        }
        const float y = box.top + (middle ? (h - std::min(metrics.height, h)) / 2 : 0.f);
        canvas.brush->SetColor(D2D1::ColorF(rgb, 1.f));
        canvas.target->DrawTextLayout(D2D1::Point2F(box.left, y), layout.get(), canvas.brush.get(),
                                      D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
};

UINT bookColor(std::wstring_view title) {
    static constexpr UINT colors[]{0x1f3a5f, 0x7a1f2b, 0x1f5f4a, 0x5a3a6b, 0x8a5a1f, 0x2b5f7a, 0x4a4a52, 0x9a3b2e};
    uint32_t hash = 2166136261u;
    for (const wchar_t c : title) hash = (hash ^ static_cast<uint32_t>(c)) * 16777619u;
    return colors[hash % std::size(colors)];
}

Crop drawBook(Pen& pen, const Artwork& art) {
    constexpr float left = 100, right = 500, bottom = 600;
    pen.rect({left, 0, right, bottom}, bookColor(art.title));
    pen.rect({left, 0, left + 28, bottom}, 0x000000, .22f);
    pen.rect({left + 28, 0, left + 31, bottom}, 0xffffff, .16f);
    pen.outline({left + 58, 44, right - 30, bottom - 44}, 0xffffff, .5f, 2.f);
    pen.text(art.title, {left + 76, 110, right - 48, 400}, L"Georgia", 54, 20, DWRITE_FONT_WEIGHT_BOLD, 0xffffff,
             DWRITE_TEXT_ALIGNMENT_CENTER);
    const float middle = (left + 58 + right - 30) / 2;
    pen.rect({middle - 40, 414, middle + 40, 416.5f}, 0xffffff, .7f);
    pen.text(art.subtitle, {left + 76, 434, right - 48, 526}, L"Segoe UI", 28, 15, DWRITE_FONT_WEIGHT_SEMI_BOLD,
             0xffffff, DWRITE_TEXT_ALIGNMENT_CENTER);
    return {left, 0, right - left, bottom};
}

D2D1_RECT_F pageBox(float aspect, float maxWidth, float maxHeight) {
    float w = maxWidth, h = w / aspect;
    if (h > maxHeight) {
        h = maxHeight;
        w = h * aspect;
    }
    const float centre = static_cast<float>(canvasSide) / 2;
    return {centre - w / 2, centre - h / 2, centre + w / 2, centre + h / 2};
}
// A white sheet with a soft shadow; `fold` cuts the top-right corner like a document icon.
Crop drawPage(Pen& pen, D2D1_RECT_F r, bool fold) {
    for (const float grow : {6.f, 4.f, 2.f, 0.f})
        pen.rect({r.left + 6 - grow, r.top + 8 - grow, r.right + 6 + grow, r.bottom + 8 + grow}, 0x000000, .05f);
    const float corner = fold ? (r.right - r.left) * .17f : 0.f;
    if (fold) {
        pen.polygon({{r.left, r.top}, {r.right - corner, r.top}, {r.right, r.top + corner}, {r.right, r.bottom},
                     {r.left, r.bottom}}, 0xffffff, 1.f, 0xb9c3d1, 2.f);
        pen.polygon({{r.right - corner, r.top}, {r.right - corner, r.top + corner}, {r.right, r.top + corner}},
                    0xe3e9f2, 1.f, 0xb9c3d1, 2.f);
    } else {
        pen.rect(r, 0xffffff);
        pen.outline(r, 0xb9c3d1, 1.f, 2.f);
    }
    const float x = std::max(0.f, r.left - 14), y = std::max(0.f, r.top - 14);
    return {x, y, std::min(static_cast<float>(canvasSide), r.right + 22) - x,
            std::min(static_cast<float>(canvasSide), r.bottom + 26) - y};
}
void textBars(Pen& pen, float left, float top, float width, float bottom, float step, float thickness, UINT rgb) {
    static constexpr float lengths[]{1.f, .94f, 1.f, .82f, .97f, .58f};
    size_t i = 0;
    for (float y = top; y + thickness <= bottom; y += step, ++i)
        pen.rect({left, y, left + width * lengths[i % std::size(lengths)], y + thickness}, rgb);
}

// Page silhouette for formats whose pages cannot be decoded (DjVu): type, size in pixels, resolution, page count.
Crop drawScan(Pen& pen, const Artwork& art) {
    const float aspect = art.width && art.height
        ? std::clamp(static_cast<float>(art.width) / static_cast<float>(art.height), .55f, 1.7f) : .72f;
    const auto page = pageBox(aspect, 500, 540);
    const auto crop = drawPage(pen, page, true);
    const float w = page.right - page.left, h = page.bottom - page.top, pad = w * .09f;
    constexpr UINT accent = 0x3b7dd8;
    pen.text(art.title, {page.left + pad, page.top + h * .06f, page.right - pad * 2.6f, page.top + h * .2f},
             L"Segoe UI", 64, 18, DWRITE_FONT_WEIGHT_BOLD, accent, DWRITE_TEXT_ALIGNMENT_LEADING);
    pen.rect({page.left + pad, page.top + h * .215f, page.left + pad + w * .16f, page.top + h * .215f + 4}, accent);
    float y = page.top + h * .3f;
    for (size_t start = 0, index = 0; start <= art.subtitle.size() && index < 3; ++index) {
        const auto end = std::min(art.subtitle.find(L'\n', start), art.subtitle.size());
        const std::wstring_view lineText = std::wstring_view(art.subtitle).substr(start, end - start);
        pen.text(lineText, {page.left + pad, y, page.right - pad, y + h * .105f}, L"Segoe UI", index ? 30.f : 40.f,
                 13, index ? DWRITE_FONT_WEIGHT_NORMAL : DWRITE_FONT_WEIGHT_SEMI_BOLD, index ? 0x5d6b7d : 0x1f2933,
                 DWRITE_TEXT_ALIGNMENT_LEADING);
        y += h * .115f;
        start = end + 1;
    }
    textBars(pen, page.left + pad, page.top + h * .72f, w - 2 * pad, page.bottom - h * .06f, std::max(14.f, h * .042f),
             std::max(4.f, h * .013f), 0xdde3ec);
    return crop;
}

// Kind glyphs for OpenDocument files without a thumbnail: text lines, a grid, a slide or shapes.
Crop drawOffice(Pen& pen, const Artwork& art) {
    using Kind = Artwork::Kind;
    const UINT accent = art.kind == Kind::sheet ? 0x1f8a3c : art.kind == Kind::slides ? 0xd9480f
                      : art.kind == Kind::drawing ? 0xd9a400 : 0x2a6099;
    const float aspect = art.kind == Kind::slides ? 1.45f : art.kind == Kind::drawing ? 1.f : .76f;
    const auto page = pageBox(aspect, 500, 540);
    const auto crop = drawPage(pen, page, art.kind == Kind::text);
    const float w = page.right - page.left, h = page.bottom - page.top, pad = w * .08f;
    const float titleBottom = page.top + h * (art.kind == Kind::slides ? .3f : .24f);
    if (art.kind == Kind::slides) pen.rect({page.left, page.top, page.right, page.top + h * .07f}, accent);
    pen.text(art.title, {page.left + pad, page.top + h * (art.kind == Kind::slides ? .1f : .06f), page.right - pad,
             titleBottom}, L"Segoe UI", 40, 15, DWRITE_FONT_WEIGHT_SEMI_BOLD, 0x2b3440, DWRITE_TEXT_ALIGNMENT_LEADING);
    const float top = titleBottom + h * .05f, bottom = page.bottom - h * .07f, width = w - 2 * pad;
    switch (art.kind) {
    case Kind::sheet: {
        const float cell = std::max(20.f, h * .075f), column = width / 4;
        const int rows = std::max(2, static_cast<int>((bottom - top) / cell));
        const float gx = page.left + pad, gridHeight = cell * static_cast<float>(rows);
        pen.rect({gx, top, gx + width, top + cell}, accent);
        pen.rect({gx, top + cell, gx + column, top + gridHeight}, accent, .22f);
        pen.rect({gx + column * 2, top + cell * 2, gx + column * 3, top + cell * 3}, accent, .12f);
        pen.rect({gx + column * 3, top + cell * 4, gx + width, top + cell * 5}, accent, .12f);
        for (int i = 0; i <= 4; ++i)
            pen.line(gx + column * static_cast<float>(i), top, gx + column * static_cast<float>(i), top + gridHeight,
                     0xb9c3d1, 1.5f);
        for (int j = 0; j <= rows; ++j)
            pen.line(gx, top + cell * static_cast<float>(j), gx + width, top + cell * static_cast<float>(j),
                     0xb9c3d1, 1.5f);
        break;
    }
    case Kind::slides: {
        const float columnEnd = page.left + pad + width * .5f;
        for (int i = 0; i < 3; ++i) {
            const float y = top + static_cast<float>(i) * (bottom - top) * .3f;
            pen.rect({page.left + pad, y + 4, page.left + pad + 9, y + 13}, accent);
            pen.rect({page.left + pad + 22, y + 5, columnEnd - static_cast<float>(i) * 14, y + 11}, 0xcfd6e0);
        }
        const float base = bottom;
        const float bar = width * .09f;
        for (int i = 0; i < 3; ++i) {
            const float x = page.left + pad + width * .62f + static_cast<float>(i) * bar * 1.5f;
            pen.rect({x, base - (bottom - top) * (.35f + .2f * static_cast<float>(i)), x + bar, base}, accent,
                     .45f + .25f * static_cast<float>(i));
        }
        break;
    }
    case Kind::drawing: {
        const float cx = page.left + w * .32f, cy = top + (bottom - top) * .32f, r = std::min(w, bottom - top) * .17f;
        pen.line(cx, cy, page.left + w * .66f, top + (bottom - top) * .7f, 0x6b7a8c, 3.f);
        pen.disc(cx, cy, r, accent);
        pen.rect({page.left + w * .5f, top + (bottom - top) * .52f, page.left + w * .82f, top + (bottom - top) * .86f},
                 0x2a6099, .9f);
        pen.polygon({{page.left + w * .12f, bottom}, {page.left + w * .34f, top + (bottom - top) * .62f},
                     {page.left + w * .46f, bottom}}, 0xd9480f, .9f);
        break;
    }
    default: {
        pen.rect({page.left + pad, top, page.left + pad + width * .5f, top + 12}, accent);
        textBars(pen, page.left + pad, top + 30, width, bottom, std::max(16.f, h * .05f), std::max(5.f, h * .014f),
                 0xcfd6e0);
        break;
    }
    }
    return crop;
}

wil::com_ptr<IWICBitmapSource> cropped(const Bitmap& full, Crop c) {
    const UINT x = std::min(static_cast<UINT>(std::max(0.f, c.x)), full.width - 1);
    const UINT y = std::min(static_cast<UINT>(std::max(0.f, c.y)), full.height - 1);
    const UINT w = std::clamp(static_cast<UINT>(std::max(1.f, c.w)), 1u, full.width - x);
    const UINT h = std::clamp(static_cast<UINT>(std::max(1.f, c.h)), 1u, full.height - y);
    std::vector<BYTE> pixels(size_t(w) * h * 4);
    for (UINT row = 0; row < h; ++row)
        std::memcpy(&pixels[size_t(row) * w * 4], full.bits + (size_t(y + row) * full.width + x) * 4, size_t(w) * 4);
    wil::com_ptr<IWICBitmap> bitmap;
    THROW_IF_FAILED(imaging()->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppPBGRA, w * 4,
                                                      static_cast<UINT>(pixels.size()), pixels.data(), bitmap.put()));
    return bitmap.query<IWICBitmapSource>();
}
}

wil::com_ptr<IWICBitmapSource> drawArtwork(const Artwork& art) {
    THROW_HR_IF(E_INVALIDARG, art.kind == Artwork::Kind::none);
    Canvas canvas(canvasSide);
    Pen pen(canvas);
    Crop crop{};
    switch (art.kind) {
    case Artwork::Kind::book: crop = drawBook(pen, art); break;
    case Artwork::Kind::scan: crop = drawScan(pen, art); break;
    default: crop = drawOffice(pen, art); break;
    }
    return cropped(canvas.finish(), crop);
}

void Card::add(std::wstring_view label, std::wstring value) {
    if (!value.empty()) facts.push_back({label, std::move(value)});
}
void Card::add(std::wstring_view label, std::string_view utf8, size_t maxChars) {
    add(label, tidy(utf8, maxChars));
}
void Card::addPictureSize(std::wstring_view label) {
    UINT w{}, h{};
    if (picture && SUCCEEDED(picture->GetSize(&w, &h)) && w && h) add(label, dimensions(w, h));
}

std::wstring summary(std::wstring_view title, std::wstring_view author, std::wstring_view fallback) {
    if (title.empty() && author.empty()) return std::wstring(fallback);
    if (title.empty()) return std::wstring(author);
    if (author.empty()) return std::wstring(title);
    return std::wstring(title) + L" \u2014 " + std::wstring(author);
}

Result<Bitmap> render(const Document& doc, UINT side, bool preview, const Card& card) try {
    CardSpec spec;
    spec.title = card.title.empty() ? card.heading : card.title;
    for (const auto& fact : card.facts)
        spec.rows.push_back({std::wstring(doc.language.text(fact.label)), fact.value});
    // Below 48 px there is no badge, so the labelled type icon says more than a tiny generated page.
    const auto artwork = [&] {
        return card.art.kind != Artwork::Kind::none && (preview || side >= 48) ? drawArtwork(card.art)
                                                                                : wil::com_ptr<IWICBitmapSource>{};
    };
    spec.image = card.picture ? card.picture : artwork();
    auto drawn = drawCard(doc, side, preview, spec);
    if (!drawn && card.picture) {   // a picture whose header decodes but whose pixels do not
        spec.image = artwork();
        drawn = drawCard(doc, side, preview, spec);
    }
    return drawn;
} catch (const wil::ResultException& e) {
    return fail("Cannot draw the document card", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory while drawing", E_OUTOFMEMORY);
}

Properties properties(const Document& doc, const Card& card) {
    Properties out;
    out.comment = card.summary;
    out.width = card.width;
    out.height = card.height;
    out.channels = card.channels;
    if (!card.title.empty()) out.details.emplace_back(std::wstring(doc.language.text(L"Title")), card.title);
    for (const auto& fact : card.facts) out.details.emplace_back(std::wstring(doc.language.text(fact.label)), fact.value);
    return out;
}
}
