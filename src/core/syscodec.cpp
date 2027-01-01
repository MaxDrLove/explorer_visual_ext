#include "card.h"
#include "groups.h"
#include "raw_dds.h"
#include "tools.h"

#if ENABLE_EXTRA_CODECS
namespace eve {
namespace {
constexpr uint64_t maxTexture = 1024 * MiB, maxDecodePixels = 4 * maxPixels;
constexpr UINT maxFrames = 64;

bool brand(Bytes b, std::string_view list) {
    if (b.size() < 12 || chars(b).substr(4, 4) != "ftyp") return false;
    const auto major = chars(b).substr(8, 4);
    return list.contains(major);
}
bool missingCodec(HRESULT hr) {
    return hr == WINCODEC_ERR_COMPONENTNOTFOUND || hr == WINCODEC_ERR_UNKNOWNIMAGEFORMAT ||
           hr == WINCODEC_ERR_COMPONENTINITIALIZEFAILURE;
}
// The frames of a DDS file are its mip levels, largest first, restarting for every cube face or array slice. Returns the
// first frame of the smallest level that still covers `side`.
UINT mipFrame(IWICBitmapDecoder& decoder, UINT frames, UINT side) {
    UINT best = 0, previous = 0;
    for (UINT i = 0; i < std::min(frames, maxFrames); ++i) {
        wil::com_ptr<IWICBitmapFrameDecode> frame;
        UINT w{}, h{};
        if (FAILED(decoder.GetFrame(i, frame.put())) || FAILED(frame->GetSize(&w, &h))) break;
        const UINT longest = std::max(w, h);
        if (!i) previous = longest;
        else if (longest > previous) break;
        else if (longest < previous) {
            if (longest < side) break;
            best = i;
            previous = longest;
        }
    }
    return best;
}
// Embedded thumbnails are only trusted when they show the picture the way the main frame does.
bool sameShape(UINT w, UINT h, UINT tw, UINT th) {
    const uint64_t a = uint64_t(tw) * h, b = uint64_t(th) * w;
    return (a > b ? a - b : b - a) * 50 <= std::max(a, b);
}
template<class T, class F> Result<T> guarded(F&& body) noexcept {
    try {
        return body();
    } catch (const wil::ResultException& e) {
        return fail("Invalid or unsupported image", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Out of memory while decoding", E_OUTOFMEMORY);
    } catch (...) {
        return fail("Invalid or unsupported image", E_FAIL);
    }
}

// Windows only decodes these when the matching codec (for example the HEIF, AV1 or JPEG XL extension) is installed;
// the DDS decoder that ships with Windows handles just a few pixel formats, so DDS files fall back to a card.
class SystemCodecHandler final : public IFormatHandler {
    using Facts = std::vector<std::pair<std::wstring, std::wstring>>;

    std::string_view name() const noexcept override { return "SystemCodecHandler"; }
    std::span<const std::string_view> extensions() const noexcept override { return groups::systemCodec; }
    bool probe(std::string_view ext, Bytes b) const override {
        const auto s = chars(b);
        if (ext == ".heic" || ext == ".heif" || ext == ".hif")
            return brand(b, "heic heix hevc hevx heim heis mif1 msf1 ");
        if (ext == ".avif") return brand(b, "avif avis mif1 msf1 ");
        if (ext == ".j2k") return s.starts_with("\xff\x4f\xff\x51"sv);
        if (ext == ".jxl") return s.starts_with("\xff\x0a"sv) || s.starts_with("\0\0\0\x0cJXL \r\n\x87\n"sv);
        if (ext == ".dds") return s.starts_with("DDS "sv);
        return s.starts_with("\0\0\0\x0cjP  \r\n\x87\n"sv);
    }
    // The decoder reads from the file itself, so only the prefix is held in memory.
    bool range_read() const noexcept override { return true; }

    static bool texture(const Document& doc) { return doc.extension == ".dds"; }
    static Result<wil::com_ptr<IWICBitmapDecoder>> decoder(const Document& doc) {
        if (doc.stream && doc.stream->size() > (texture(doc) ? maxTexture : maxInput))
            return fail("Format size limit exceeded", E_INVALIDARG);
        const auto stream = doc.stream ? doc.stream->rewind() : memoryStream(doc.data);
        wil::com_ptr<IWICBitmapDecoder> result;
        const auto hr = imaging()->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                                           result.put());
        if (FAILED(hr))
            return fail(missingCodec(hr) ? "No WIC codec is installed for this format" : "Invalid or unsupported image", hr);
        return result;
    }
    // The picture to draw: the embedded thumbnail when that is enough, the right mip level of a texture, or a frame
    // scaled down in the codec so that images above the 16 MP limit of scale() still get a thumbnail.
    static Result<wil::com_ptr<IWICBitmapSource>> picture(const Document& doc, UINT side, bool preview) {
        auto codec = decoder(doc);
        if (!codec) return std::unexpected(codec.error());
        UINT frames{};
        THROW_IF_FAILED((*codec)->GetFrameCount(&frames));
        THROW_HR_IF(WINCODEC_ERR_FRAMEMISSING, !frames);
        wil::com_ptr<IWICBitmapFrameDecode> frame;
        THROW_IF_FAILED((*codec)->GetFrame(texture(doc) ? mipFrame(**codec, frames, side) : 0, frame.put()));
        UINT w{}, h{};
        THROW_IF_FAILED(frame->GetSize(&w, &h));
        if (!preview && !texture(doc)) {
            wil::com_ptr<IWICBitmapSource> thumbnail;
            UINT tw{}, th{};
            if (SUCCEEDED(frame->GetThumbnail(thumbnail.put())) && thumbnail && SUCCEEDED(thumbnail->GetSize(&tw, &th)) &&
                validImage(tw, th) && std::max(tw, th) >= side && sameShape(w, h, tw, th))
                return thumbnail;
        }
        auto whole = frame.query<IWICBitmapSource>();
        if (validImage(w, h)) return whole;
        THROW_HR_IF(WINCODEC_ERR_IMAGESIZEOUTOFRANGE, !w || !h || uint64_t(w) * h > maxDecodePixels);
        const UINT target = std::clamp(side, 1u, maxSide), longest = std::max(w, h);
        wil::com_ptr<IWICBitmapScaler> scaler;
        THROW_IF_FAILED(imaging()->CreateBitmapScaler(scaler.put()));
        THROW_IF_FAILED(scaler->Initialize(whole.get(), std::max(1u, static_cast<UINT>(uint64_t(w) * target / longest)),
                                           std::max(1u, static_cast<UINT>(uint64_t(h) * target / longest)),
                                           WICBitmapInterpolationModeFant));
        return scaler.query<IWICBitmapSource>();
    }

    static Facts facts(const Document& doc, const dds::Header& h) {
        const auto& t = doc.language;
        Facts rows;
        rows.emplace_back(t.text(L"Image size"), h.kind == dds::Kind::volume
                                                     ? std::format(L"{} x {} x {}", h.width, h.height, h.depth)
                                                     : std::format(L"{} x {}", h.width, h.height));
        if (!h.format.empty()) rows.emplace_back(t.text(L"Format"), widen(h.format));
        rows.emplace_back(t.text(L"Mip levels"), std::to_wstring(h.mips));
        rows.emplace_back(t.text(L"Type"), t.text(h.kind == dds::Kind::cubemap ? L"Cubemap"
                                                  : h.kind == dds::Kind::volume ? L"Volume texture" : L"2D texture"));
        if (h.arraySize > 1) rows.emplace_back(t.text(L"Array size"), std::to_wstring(h.arraySize));
        return rows;
    }
    static Result<Bitmap> card(const Document& doc, const dds::Header& h, UINT side, bool preview) {
        CardSpec spec;
        for (auto& [label, value] : facts(doc, h)) spec.rows.push_back({std::move(label), std::move(value)});
        spec.rows.push_back({std::wstring(doc.language.text(L"Note")),
                             std::wstring(doc.language.text(L"No preview for this DDS pixel format"))});
        return drawCard(doc, side, preview, spec);
    }
    static Result<Bitmap> render(const Document& doc, UINT side, bool preview) {
        const auto header = texture(doc) ? dds::parse(doc.data) : std::nullopt;
        auto bitmap = guarded<Bitmap>([&]() -> Result<Bitmap> {
            auto source = picture(doc, side, preview);
            if (!source) return std::unexpected(source.error());
            return scale(source->get(), side);
        });
        if (bitmap || !header) return bitmap;
        return guarded<Bitmap>([&] { return card(doc, *header, side, preview); });
    }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override { return render(doc, side, false); }
    Result<Bitmap> render_preview(const Document& doc, UINT side) const override { return render(doc, side, true); }

    Result<Properties> read_properties(const Document& doc) const override {
        return guarded<Properties>([&]() -> Result<Properties> {
            if (const auto header = texture(doc) ? dds::parse(doc.data) : std::nullopt) {
                auto comment = std::format(L"{} x {}", header->width, header->height);
                if (!header->format.empty()) comment += L" | " + widen(header->format);
                return Properties{.comment = std::move(comment), .width = header->width, .height = header->height,
                                  .details = facts(doc, *header)};
            }
            auto codec = decoder(doc);
            if (!codec) return std::unexpected(codec.error());
            wil::com_ptr<IWICBitmapFrameDecode> frame;
            THROW_IF_FAILED((*codec)->GetFrame(0, frame.put()));
            UINT w{}, h{};
            THROW_IF_FAILED(frame->GetSize(&w, &h));
            return Properties{.comment = std::format(L"{} x {}", w, h), .width = w, .height = h};
        });
    }
};
}
const IFormatHandler& systemCodec() { static SystemCodecHandler h; return h; }
}
#endif
