#include "typesetter.h"

namespace eve {
namespace {
constexpr size_t maxFrames = 64;
struct Frame {
    wil::com_ptr<IWICBitmapSource> source;
    UINT width{}, height{};
};

Result<std::vector<Frame>> frames(const Document& doc) try {
    std::vector<Frame> out;
    auto wic = imaging();
    auto add = [&](IWICBitmapSource* source) {
        Frame f{wil::com_ptr<IWICBitmapSource>(source)};
        THROW_IF_FAILED(source->GetSize(&f.width, &f.height));
        if (validImage(f.width, f.height)) out.push_back(std::move(f));
    };
    if (doc.extension == ".icns") {
        // Modern ICNS entries embed whole PNG files; the legacy RLE entries are not decoded.
        const size_t total = std::min<size_t>(number(doc.data, 4, 4), doc.data.size());
        for (size_t pos = 8; pos + 8 <= total && out.size() < maxFrames;) {
            const size_t length = number(doc.data, pos + 4, 4);
            if (length < 8 || length > total - pos) break;
            const Bytes payload = Bytes(doc.data).subspan(pos + 8, length - 8);
            wil::com_ptr<IWICBitmapDecoder> decoder;
            wil::com_ptr<IWICBitmapFrameDecode> frame;
            if (chars(payload).starts_with("\x89PNG"sv) && SUCCEEDED(wic->CreateDecoderFromStream(
                    memoryStream(payload).get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.put())) &&
                SUCCEEDED(decoder->GetFrame(0, frame.put())))
                add(frame.get());
            pos += length;
        }
    } else {
        wil::com_ptr<IWICBitmapDecoder> decoder;
        THROW_IF_FAILED(wic->CreateDecoderFromStream(memoryStream(doc.data).get(), nullptr,
            WICDecodeMetadataCacheOnDemand, decoder.put()));
        UINT count{};
        THROW_IF_FAILED(decoder->GetFrameCount(&count));
        for (UINT i = 0; i < std::min<UINT>(count, maxFrames); ++i) {
            wil::com_ptr<IWICBitmapFrameDecode> frame;
            THROW_IF_FAILED(decoder->GetFrame(i, frame.put()));
            add(frame.get());
        }
    }
    if (out.empty()) return fail("No supported image in icon file");
    std::ranges::stable_sort(out, std::ranges::greater{}, [](const Frame& f) { return uint64_t(f.width) * f.height; });
    return out;
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported icon file", e.GetErrorCode());
}

wil::com_ptr<ID2D1Bitmap> load(ID2D1RenderTarget* target, IWICBitmapSource* source) {
    wil::com_ptr<IWICFormatConverter> converter;
    THROW_IF_FAILED(imaging()->CreateFormatConverter(converter.put()));
    THROW_IF_FAILED(converter->Initialize(source, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                          WICBitmapPaletteTypeCustom));
    wil::com_ptr<ID2D1Bitmap> bitmap;
    THROW_IF_FAILED(target->CreateBitmapFromWicBitmap(converter.get(), bitmap.put()));
    return bitmap;
}

Result<Bitmap> thumbnail(const Document& doc, UINT side) {
    auto list = frames(doc);
    if (!list) return std::unexpected(list.error());
    auto source = list->front().source;
    const auto longest = std::max(list->front().width, list->front().height);
    wil::com_ptr<IWICBitmapScaler> enlarged;
    // Small icons are enlarged by whole factors so the pixels stay crisp.
    if (const UINT factor = side / longest; factor >= 2) {
        THROW_IF_FAILED(imaging()->CreateBitmapScaler(enlarged.put()));
        THROW_IF_FAILED(enlarged->Initialize(source.get(), list->front().width * factor,
            list->front().height * factor, WICBitmapInterpolationModeNearestNeighbor));
        source = enlarged;
    }
    auto bitmap = scale(source.get(), side);
    stampBadge(bitmap, doc);
    return bitmap;
}

Result<Bitmap> sheet(const Document& doc, UINT side) {
    auto list = frames(doc);
    if (!list) return std::unexpected(list.error());
    Canvas canvas(side);
    const bool light = lightTheme();
    const float edge = static_cast<float>(side);
    canvas.fill({0, 0, edge, edge}, light ? 0xffffff : 0x1b2433);
    const float cell = std::max(8.f, edge / 32);
    for (int y = 0; y * cell < edge; ++y)
        for (float x = (y % 2) * cell; x < edge; x += 2 * cell)
            canvas.fill({x, y * cell, x + cell, y * cell + cell}, light ? 0xeceff2 : 0x232e40);

    const float margin = edge * .04f;
    const auto& hero = list->front();
    const float heroLimit = edge * (list->size() > 1 ? .56f : .8f);
    float zoom = heroLimit / static_cast<float>(std::max(hero.width, hero.height));
    if (zoom > 1) zoom = std::floor(zoom);
    const float heroWidth = static_cast<float>(hero.width) * zoom, heroHeight = static_cast<float>(hero.height) * zoom;
    const float heroTop = margin + (heroLimit - heroHeight) / 2;
    const auto draw = [&](const Frame& frame, float x, float y, float w, float h) {
        const bool enlarging = w > static_cast<float>(frame.width);
        canvas.target->DrawBitmap(load(canvas.target.get(), frame.source.get()).get(), D2D1::RectF(x, y, x + w, y + h), 1.f,
            enlarging ? D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    };
    draw(hero, (edge - heroWidth) / 2, heroTop, heroWidth, heroHeight);

    const float font = std::clamp(edge / 42, 9.f, 16.f), step = font * 1.5f;
    Typesetter print(canvas, font, light, doc.language);
    const auto label = [&](const Frame& f, float center, float y) {
        const auto text = std::format(L"{} x {}", f.width, f.height);
        const float width = font * .56f * static_cast<float>(text.size());
        print.draw(text, center - width / 2, y, width + font, step, Typesetter::faint);
    };
    print.draw(std::format(L"{} x {}", hero.width, hero.height), (edge - heroWidth) / 2, heroTop + heroHeight + step * .2f,
               heroWidth + margin, step, Typesetter::faint);
    if (list->size() > 1) {
        // Remaining sizes sit in one row at natural size (shrunk to fit), each in a cell wide enough for its label.
        float total = 0;
        for (size_t i = 1; i < list->size(); ++i) total += static_cast<float>((*list)[i].width) + margin;
        const float shrink = std::min(1.f, (edge - 2 * margin) / std::max(total, 1.f));
        const float gap = margin * .6f;
        const auto slot = [&](const Frame& f) { return std::max(static_cast<float>(f.width) * shrink, font * 4); };
        float used = -gap;
        for (size_t i = 1; i < list->size(); ++i) used += slot((*list)[i]) + gap;
        float x = std::max(margin, (edge - used) / 2);
        const float rowTop = heroTop + heroLimit + step * 1.6f;
        for (size_t i = 1; i < list->size() && x + font * 4 <= edge + 1; ++i) {
            const auto& f = (*list)[i];
            const float w = static_cast<float>(f.width) * shrink, h = static_cast<float>(f.height) * shrink;
            const float width = slot(f);
            if (rowTop + h + step > edge) break;
            draw(f, x + (width - w) / 2, rowTop, w, h);
            label(f, x + width / 2, rowTop + h + step * .15f);
            x += width + gap;
        }
    }
    return canvas.finish();
}

class IconFileHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "IconFileHandler"; }
    std::span<const std::string_view> extensions() const noexcept override {
        static constexpr std::string_view list[]{".ico", ".cur", ".icns"};
        return list;
    }
    bool probe(std::string_view ext, Bytes b) const override {
        if (ext == ".icns") return chars(b).starts_with("icns");
        return b.size() >= 22 && number(b, 0, 2, true) == 0 && number(b, 2, 2, true) == (ext == ".cur" ? 2u : 1u) &&
               number(b, 4, 2, true) >= 1;
    }
    Result<Bitmap> render_thumbnail(const Document& d, UINT side) const override { return thumbnail(d, side); }
    Result<Bitmap> render_preview(const Document& d, UINT side) const override { return sheet(d, side); }
    Result<Properties> read_properties(const Document& doc) const override {
        auto list = frames(doc);
        if (!list) return std::unexpected(list.error());
        std::wstring sizes;
        for (const auto& f : *list) sizes += std::format(L"{}{} x {}", sizes.empty() ? L"" : L", ", f.width, f.height);
        const auto n = list->size();
        return Properties{.comment = std::format(L"{} {}: {}", n, doc.language.text(n == 1 ? L"image" : L"images"), sizes),
                          .width = list->front().width, .height = list->front().height, .channels = 4};
    }
};
}
const IFormatHandler& iconFile() { static IconFileHandler h; return h; }
}
