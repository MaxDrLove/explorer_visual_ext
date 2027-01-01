#include "folder_page.h"
#include "folder_list.h"
#include "graphics.h"
#include "tools.h"
#include <cmath>
#include <unordered_map>

namespace eve::dirlist {
Layout layoutOf(UINT width, UINT height, UINT dpi, bool footer) noexcept {
    Layout layout;
    layout.width = width;
    layout.height = height;
    layout.dpi = dpi;
    const float scale = static_cast<float>(dpi) / 96.f;
    layout.scale = scale;
    const auto whole = [scale](float units) { return std::round(units * scale); };
    layout.margin = whole(14);
    layout.gap = whole(12);
    layout.glyph = whole(16);
    layout.headerHeight = whole(60);
    layout.columnHeight = whole(26);
    layout.rowHeight = whole(24);
    layout.footerHeight = footer ? layout.rowHeight : 0.f;
    layout.listTop = layout.headerHeight + layout.columnHeight;
    layout.listBottom = std::max(layout.listTop, static_cast<float>(height) - layout.footerHeight);
    layout.capacity = static_cast<size_t>((layout.listBottom - layout.listTop) / layout.rowHeight);

    // Columns are added while the name keeps a readable width: Size first, then Type, then Modified.
    const float sizeWidth = whole(72), typeWidth = whole(132), modifiedWidth = whole(124), nameMinimum = whole(128);
    float room = static_cast<float>(width) - 2 * layout.margin;
    const auto take = [&](float columnWidth) {
        if (room - layout.gap - columnWidth < nameMinimum) return false;
        room -= layout.gap + columnWidth;
        return true;
    };
    layout.showSize = take(sizeWidth);
    layout.showType = layout.showSize && take(typeWidth);
    layout.showModified = layout.showType && take(modifiedWidth);

    // Left to right: Name | Type | Size | Modified. The columns are placed from the right edge.
    float edge = static_cast<float>(width) - layout.margin;
    if (layout.showModified) {
        layout.modifiedRight = edge;
        layout.modifiedLeft = edge - modifiedWidth;
        edge = layout.modifiedLeft - layout.gap;
    }
    if (layout.showSize) {
        layout.sizeRight = edge;
        layout.sizeLeft = edge - sizeWidth;
        edge = layout.sizeLeft - layout.gap;
    }
    if (layout.showType) {
        layout.typeRight = edge;
        layout.typeLeft = edge - typeWidth;
        edge = layout.typeLeft - layout.gap;
    }
    layout.nameLeft = layout.margin + layout.glyph + whole(8);
    layout.nameRight = edge;
    return layout;
}
}

namespace eve {
namespace {
using dirlist::Entry;
using dirlist::Layout;
using dirlist::Listing;

struct Palette {
    UINT page, panel, rule, text, muted, faint, stripe;   // the page
    UINT sheet, edge, corner;                              // the glyph of a file
};
constexpr Palette kLight{0xffffff, 0xf6f8fa, 0xd0d7de, 0x24292f, 0x57606a, 0x8c959f, 0xf6f8fa,
                         0xf7f9fc, 0x8d9bb0, 0xdde4ee};
constexpr Palette kDark{0x0d1117, 0x161b22, 0x30363d, 0xe6edf3, 0x8b949e, 0x6e7681, 0x161b22,
                        0x21262d, 0x6e7681, 0x30363d};
constexpr UINT kFolderBack = 0x3f9cf2, kFolderFront = 0x54aeff, kNeutralBand = 0x8c959f;
constexpr float kHiddenOpacity = .55f;

// The band on a file's glyph has the colour of the type icon of the handler that claims the extension.
UINT bandColor(std::wstring_view name) {
    static const auto claimed = [] {
        std::unordered_map<std::string, UINT> colors;
        for (const auto* handler : HandlerRegistry::handlers())
            for (const auto extension : handler->extensions())
                colors.try_emplace(std::string(extension), iconColor(handler->name(), extension));
        return colors;
    }();
    const auto extension = HandlerRegistry::extensionOf(name);
    if (extension.empty()) return kNeutralBand;
    if (const auto found = claimed.find(extension); found != claimed.end()) return found->second;
    static constexpr std::string_view images[]{".png", ".jpg", ".jpeg", ".jpe", ".jfif", ".gif", ".bmp", ".dib",
                                               ".tif", ".tiff", ".webp", ".jxr", ".heic", ".heif", ".avif"};
    if (std::ranges::contains(images, extension)) return 0x7b4ed8;
    if (extension == ".pdf") return 0xd9483b;
    return kNeutralBand;
}

wil::com_ptr<ID2D1PathGeometry> polygon(ID2D1Factory& factory, std::initializer_list<D2D1_POINT_2F> points) {
    wil::com_ptr<ID2D1PathGeometry> path;
    THROW_IF_FAILED(factory.CreatePathGeometry(path.put()));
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
    return path;
}

wil::com_ptr<IDWriteTextFormat> textFormat(IDWriteFactory& factory, const std::wstring& locale, float size,
                                           DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT alignment) {
    wil::com_ptr<IDWriteTextFormat> format;
    THROW_IF_FAILED(factory.CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                             DWRITE_FONT_STRETCH_NORMAL, size, locale.c_str(), format.put()));
    THROW_IF_FAILED(format->SetTextAlignment(alignment));
    THROW_IF_FAILED(format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
    THROW_IF_FAILED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
    wil::com_ptr<IDWriteInlineObject> ellipsis;
    THROW_IF_FAILED(factory.CreateEllipsisTrimmingSign(format.get(), ellipsis.put()));
    const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    THROW_IF_FAILED(format->SetTrimming(&trimming, ellipsis.get()));
    return format;
}

class Page {
    const Layout& layout_;
    const Palette& colors_;
    Language language_;
    std::wstring locale_;
    Canvas canvas_;
    ID2D1RenderTarget& target_;
    ID2D1SolidColorBrush& brush_;
    float hair_;   // thickness of a rule
    wil::com_ptr<IDWriteTextFormat> title_, summary_, heading_, headingRight_, cell_, cellRight_, note_;
    wil::com_ptr<ID2D1PathGeometry> sheet_, fold_;
    wil::com_ptr<ID2D1Layer> veil_;

    [[nodiscard]] float whole(float units) const { return std::round(units * layout_.scale); }
    [[nodiscard]] float right() const { return static_cast<float>(layout_.width); }

    void text(std::wstring_view value, IDWriteTextFormat& format, D2D1_RECT_F box, UINT rgb, float opacity = 1.f) {
        if (value.empty() || box.right <= box.left) return;
        brush_.SetColor(D2D1::ColorF(rgb, opacity));
        target_.DrawText(value.data(), static_cast<UINT32>(value.size()), &format, box, &brush_,
                         D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    void rule(float top) { canvas_.fill({0, top, right(), top + hair_}, colors_.rule); }

    // Both glyphs are drawn in a 16-unit cell scaled by k, so that one code path serves rows and header.
    void place(float x, float y, float k) {
        target_.SetTransform(D2D1::Matrix3x2F::Scale(k, k) * D2D1::Matrix3x2F::Translation(x, y));
    }
    void folderGlyph(float x, float y, float k) {
        place(x, y, k);
        brush_.SetColor(D2D1::ColorF(kFolderBack));
        target_.FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0, 2, 7, 6), 1.f, 1.f), &brush_);
        target_.FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0, 4, 16, 14), 1.5f, 1.5f), &brush_);
        brush_.SetColor(D2D1::ColorF(kFolderFront));
        target_.FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0, 6, 16, 14), 1.5f, 1.5f), &brush_);
        target_.SetTransform(D2D1::Matrix3x2F::Identity());
    }
    void fileGlyph(float x, float y, UINT band) {
        const float k = layout_.scale;
        place(x, y, k);
        const float stroke = hair_ / k;
        brush_.SetColor(D2D1::ColorF(colors_.sheet));
        target_.FillGeometry(sheet_.get(), &brush_);
        brush_.SetColor(D2D1::ColorF(colors_.corner));
        target_.FillGeometry(fold_.get(), &brush_);
        brush_.SetColor(D2D1::ColorF(colors_.edge));
        target_.DrawGeometry(sheet_.get(), &brush_, stroke);
        target_.DrawGeometry(fold_.get(), &brush_, stroke);
        brush_.SetColor(D2D1::ColorF(band));
        target_.FillRectangle(D2D1::RectF(1, 7, 15, 12), &brush_);
        target_.SetTransform(D2D1::Matrix3x2F::Identity());
    }
    // A glyph is made of overlapping shapes: a layer fades it as one piece instead of letting the shapes add up.
    template <typename Draw>
    void faded(float x, float y, float opacity, Draw&& draw) {
        if (opacity >= 1.f) return draw();
        if (!veil_) THROW_IF_FAILED(target_.CreateLayer(nullptr, veil_.put()));
        const float cell = layout_.glyph + 1;
        target_.PushLayer(D2D1::LayerParameters(D2D1::RectF(x - 1, y - 1, x + cell, y + cell), nullptr,
                                                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), opacity),
                          veil_.get());
        draw();
        target_.PopLayer();
    }

    void header(const Listing& data, std::wstring_view path) {
        const auto& l = layout_;
        canvas_.fill({0, 0, right(), l.headerHeight - hair_}, colors_.panel);
        rule(l.headerHeight - hair_);
        const float k = 1.875f * l.scale;   // the folder shape is 30 px wide at 100%
        folderGlyph(l.margin, std::floor((l.headerHeight - hair_ - 12 * k) / 2) - 2 * k, k);
        const float left = l.margin + whole(30) + whole(12), edge = right() - l.margin;
        const auto name = dirlist::shownName(dirlist::folderTitle(path));
        text(name, *title_, {left, whole(10), edge, whole(32)}, colors_.text);
        text(dirlist::summaryText(data, language_), *summary_, {left, whole(32), edge, whole(50)}, colors_.muted);
    }
    void headings() {
        const auto& l = layout_;
        const float top = l.headerHeight, bottom = l.listTop - hair_;
        rule(bottom);
        const auto label = [&](std::wstring_view english, IDWriteTextFormat& format, float from, float to) {
            text(language_.text(english), format, {from, top, to, bottom}, colors_.muted);
        };
        label(L"Name", *heading_, l.nameLeft, l.nameRight);
        if (l.showType) label(L"Type", *heading_, l.typeLeft, l.typeRight);
        if (l.showSize) label(L"Size", *headingRight_, l.sizeLeft, l.sizeRight);
        if (l.showModified) label(L"Date modified", *heading_, l.modifiedLeft, l.modifiedRight);
    }
    void rows(const Listing& data, size_t start, size_t visible) {
        const auto& l = layout_;
        for (size_t i = 0; i < visible; ++i) {
            const Entry& entry = data.entries[start + i];
            const float top = l.listTop + static_cast<float>(i) * l.rowHeight, bottom = top + l.rowHeight;
            if ((start + i) % 2 == 1) canvas_.fill({0, top, right(), bottom}, colors_.stripe);
            const float opacity = entry.hidden() ? kHiddenOpacity : 1.f;
            const float glyphTop = top + std::floor((l.rowHeight - l.glyph) / 2);
            faded(l.margin, glyphTop, opacity, [&] {
                if (entry.folder()) folderGlyph(l.margin, glyphTop, l.scale);
                else fileGlyph(l.margin, glyphTop, bandColor(entry.name));
            });
            text(dirlist::shownName(entry.name), *cell_, {l.nameLeft, top, l.nameRight, bottom}, colors_.text, opacity);
            if (l.showType)
                text(dirlist::typeText(entry, language_), *cell_, {l.typeLeft, top, l.typeRight, bottom}, colors_.muted,
                     opacity);
            if (l.showSize && !entry.folder())
                text(sizeText(entry.size, language_), *cellRight_, {l.sizeLeft, top, l.sizeRight, bottom}, colors_.muted,
                     opacity);
            if (l.showModified)
                text(dirlist::dateText(entry.modified, locale_), *cell_, {l.modifiedLeft, top, l.modifiedRight, bottom},
                     colors_.muted, opacity);
        }
    }
    void footer(const std::wstring& message) {
        const auto& l = layout_;
        const float top = static_cast<float>(l.height) - l.footerHeight;
        canvas_.fill({0, top, right(), static_cast<float>(l.height)}, colors_.panel);
        rule(top);
        text(message, *cell_, {l.margin, top, right() - l.margin, static_cast<float>(l.height)}, colors_.muted);
    }
    void empty() {
        const auto& l = layout_;
        text(language_.text(L"This folder is empty"), *note_,
             {l.margin, l.headerHeight, right() - l.margin, static_cast<float>(l.height) - whole(40)}, colors_.faint);
    }

public:
    Page(const Layout& layout, const Palette& colors, Language language)
        : layout_(layout), colors_(colors), language_(language), locale_(language.locale()),
          canvas_(layout.width, layout.height), target_(*canvas_.target), brush_(*canvas_.brush),
          hair_(std::max(1.f, std::round(layout.scale))) {
        wil::com_ptr<IDWriteFactory> dwrite;
        THROW_IF_FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                            reinterpret_cast<IUnknown**>(dwrite.put())));
        const float s = layout.scale;
        constexpr auto left = DWRITE_TEXT_ALIGNMENT_LEADING, end = DWRITE_TEXT_ALIGNMENT_TRAILING;
        constexpr auto normal = DWRITE_FONT_WEIGHT_NORMAL, semibold = DWRITE_FONT_WEIGHT_SEMI_BOLD;
        title_ = textFormat(*dwrite, locale_, 14 * s, semibold, left);
        summary_ = textFormat(*dwrite, locale_, 12 * s, normal, left);
        heading_ = textFormat(*dwrite, locale_, 12 * s, semibold, left);
        headingRight_ = textFormat(*dwrite, locale_, 12 * s, semibold, end);
        cell_ = textFormat(*dwrite, locale_, 12 * s, normal, left);
        cellRight_ = textFormat(*dwrite, locale_, 12 * s, normal, end);
        note_ = textFormat(*dwrite, locale_, 14 * s, normal, DWRITE_TEXT_ALIGNMENT_CENTER);
        // The sheet of a file glyph, in the same 16-unit cell as the folder.
        sheet_ = polygon(*canvas_.factory, {{3.5f, 1.5f}, {9.f, 1.5f}, {12.5f, 5.f}, {12.5f, 14.5f}, {3.5f, 14.5f}});
        fold_ = polygon(*canvas_.factory, {{9.f, 1.5f}, {9.f, 5.f}, {12.5f, 5.f}});
        target_.SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        canvas_.fill({0, 0, right(), static_cast<float>(layout.height)}, colors.page);
    }

    Bitmap render(const Listing& data, std::wstring_view path, size_t start, size_t visible) {
        header(data, path);
        if (data.entries.empty() && !data.omitted) {
            empty();
        } else {
            headings();
            rows(data, start, visible);
        }
        if (layout_.footerHeight > 0) footer(dirlist::moreText(data, language_));
        return canvas_.finish();
    }
};
}

Result<PreviewPage> folderPage(std::wstring_view path, Language language, UINT side, Viewport view, size_t first) try {
    UINT width = side, height = side;
    if (view.width && view.height) {
        width = std::clamp<UINT>(view.width, 240, maxSide);
        height = std::clamp<UINT>(view.height, 160, maxSide);
    }
    if (!width || !height || width > maxSide || height > maxSide) return fail("Invalid page size", E_INVALIDARG);
    const UINT dpi = std::clamp<UINT>(view.dpi, 96, 384);
    auto listing = dirlist::cached(path, dirlist::settings());
    if (!listing) return std::unexpected(listing.error());
    const Listing& data = **listing;
    const auto layout = dirlist::layoutOf(width, height, dpi, data.omitted != 0 || data.incomplete);
    const size_t count = data.entries.size();
    const size_t start = count > layout.capacity ? std::min(first, count - layout.capacity) : 0;
    const size_t visible = std::min(layout.capacity, count - start);
    Page page(layout, lightTheme() ? kLight : kDark, language);
    return PreviewPage{page.render(data, path, start, visible), start, visible, count > layout.capacity ? count : 0};
} catch (const wil::ResultException& e) {
    return fail("Cannot draw the folder page", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory", E_OUTOFMEMORY);
} catch (const std::exception&) {
    return fail("Cannot draw the folder page", E_FAIL);
} catch (...) {
    return fail("Cannot draw the folder page", E_FAIL);
}
}
