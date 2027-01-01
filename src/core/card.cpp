#include "card.h"
#include "typesetter.h"

namespace eve {
Result<Bitmap> drawCard(const Document& doc, UINT side, bool preview, const CardSpec& card) try {
    const auto label = iconLabel(doc.extension);
    const UINT accent = iconColor(doc.handler->name(), doc.extension);
    if (!preview) {
        if (!card.image) return typeIcon(label, accent, side);
        auto bitmap = scale(card.image.get(), side);
        if (card.badge) stampBadge(bitmap, doc);
        return bitmap;
    }
    Canvas canvas(side);
    const bool light = lightTheme();
    const auto edge = static_cast<float>(side);
    const float font = std::clamp(edge / 38, 10.f, 19.f), step = font * 1.42f, margin = font * .7f;
    Typesetter print(canvas, font, light, doc.language);
    canvas.fill({0, 0, edge, edge}, light ? 0xf7f9fc : 0x151d29);
    const float head = step * 1.6f;
    canvas.fill({0, 0, edge, head}, light ? 0xdceaff : 0x273956);
    const float chip = font * (.66f * static_cast<float>(label.size()) + 1.3f);
    canvas.fill({margin, (head - step) / 2, margin + chip, (head + step) / 2}, accent);
    print.draw(label, margin + font * .65f, (head - step) / 2, chip, step, Typesetter::badge);
    const float titleX = margin * 2 + chip;
    print.draw(card.title.empty() ? label : card.title, titleX, (head - step) / 2, edge - titleX - margin, step,
               Typesetter::heading, {}, false, true);

    const float top = head + margin, available = edge - top - margin;
    const size_t fit = static_cast<size_t>(std::max(0.f, std::floor((card.image ? available * .36f : available) / step)));
    const size_t shown = std::min(card.rows.size(), fit);
    const float rowsTop = edge - margin - static_cast<float>(shown) * step;
    if (card.image) {
        const float areaH = rowsTop - margin - top, areaW = edge - margin * 2;
        if (areaH > step) {
            canvas.fill({margin, top, margin + areaW, top + areaH}, light ? 0xeaeff6 : 0x1d2736);
            const auto picture = scale(card.image.get(), static_cast<UINT>(std::max(areaW, areaH)));
            wil::com_ptr<ID2D1Bitmap> bitmap;
            THROW_IF_FAILED(canvas.target->CreateBitmap({picture.width, picture.height}, picture.bits,
                picture.width * 4, D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96), bitmap.put()));
            const float factor = std::min({areaW / static_cast<float>(picture.width),
                                           areaH / static_cast<float>(picture.height), 3.f});
            const float w = static_cast<float>(picture.width) * factor, h = static_cast<float>(picture.height) * factor;
            const float x = margin + (areaW - w) / 2, y = top + (areaH - h) / 2;
            canvas.target->DrawBitmap(bitmap.get(), D2D1::RectF(x, y, x + w, y + h), 1.f,
                                      D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
    }
    float labelWidth = 0;
    for (size_t i = 0; i < shown; ++i)
        labelWidth = std::max(labelWidth, static_cast<float>(card.rows[i].label.size()) * font * .62f);
    labelWidth = std::min(labelWidth + margin, edge * .4f);
    float y = card.image ? rowsTop : top;
    for (size_t i = 0; i < shown; ++i, y += step) {
        print.draw(card.rows[i].label, margin, y, labelWidth, step, Typesetter::faint, {}, false, true);
        print.draw(card.rows[i].value, margin + labelWidth, y, edge - margin * 2 - labelWidth, step,
                   Typesetter::plain, {}, false, true);
    }
    return canvas.finish();
} catch (const wil::ResultException& e) {
    return fail("Cannot draw the document card", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory while drawing", E_OUTOFMEMORY);
}
}
