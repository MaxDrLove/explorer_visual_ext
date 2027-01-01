#include "card.h"
#include "groups.h"
#include "img_common.h"

// Owner: raster agent. OpenEXR images and KTX / KTX2 textures. The decoders live in img_exr.cpp and img_ktx.cpp and work
// on the document stream, so huge files are never read whole. What cannot be shown (deep images, Basis Universal
// textures, very large files...) becomes an information card that still lists what the header says.
#if ENABLE_EXTRA_CODECS
namespace eve {
namespace {
constexpr std::string_view kKtx1{"\xab" "KTX 11\xbb\r\n\x1a\n", 12};
constexpr std::string_view kKtx2{"\xab" "KTX 20\xbb\r\n\x1a\n", 12};

bool openExr(Bytes b) { return b.size() >= 8 && number(b, 0, 4, true) == 0x01312f76u && octet(b, 4) == 2; }
bool textureFile(Bytes b) {
    const auto s = chars(b);
    return s.starts_with(kKtx1) || s.starts_with(kKtx2);
}

Result<img::Picture> load(const Document& doc, bool decode, UINT side) {
    return doc.extension == ".exr" ? img::decodeExr(doc, decode, side) : img::decodeKtx(doc, decode, side);
}

Result<Bitmap> card(const Document& doc, UINT side, bool preview, const img::Picture& p) {
    CardSpec spec;
    spec.title = p.format;
    spec.rows.push_back({L"Dimensions", std::format(L"{} x {}", p.sourceW ? p.sourceW : p.w, p.sourceH ? p.sourceH : p.h)});
    for (const auto& [label, value] : p.details)
        spec.rows.push_back({img::translated(doc, label), img::translated(doc, value)});
    spec.rows.push_back({img::translated(doc, L"Note"), img::translated(doc, p.undecoded)});
    return drawCard(doc, side, preview, spec);
}

class RasterExtraHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "RasterExtraHandler"; }
    std::span<const std::string_view> extensions() const noexcept override { return groups::rasterExtra; }
    bool range_read() const noexcept override { return true; }
    bool probe(std::string_view ext, Bytes prefix) const override {
        return ext == ".exr" ? openExr(prefix) : textureFile(prefix);
    }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override { return show(doc, side, false); }
    Result<Bitmap> render_preview(const Document& doc, UINT side) const override { return show(doc, side, true); }
    Result<Properties> read_properties(const Document& doc) const override {
        return img::guarded([&]() -> Result<Properties> {
            auto picture = load(doc, false, 0);
            if (!picture) return std::unexpected(picture.error());
            if (!picture->undecoded.empty()) picture->note(L"Note", picture->undecoded);
            return img::properties(doc, *picture);
        });
    }

    static Result<Bitmap> show(const Document& doc, UINT side, bool preview) {
        return img::guarded([&]() -> Result<Bitmap> {
            auto picture = load(doc, true, side);
            if (!picture) return std::unexpected(picture.error());
            if (!picture->undecoded.empty()) return card(doc, side, preview, *picture);
            return img::present(*picture, side);
        });
    }
};
}
const IFormatHandler& rasterExtra() { static RasterExtraHandler h; return h; }
}
#endif
