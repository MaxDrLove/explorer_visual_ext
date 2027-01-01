#pragma once
#include "graphics.h"
#include <bit>
#include <cmath>
#include <optional>

// Shared pieces of the raster decoders (PNM/PAM/PFM, XBM/XPM, PCX, Radiance HDR, PSD/PSB, OpenEXR, KTX/KTX2).
// A decoder works on a bounded byte range and produces a Picture: straight (non-premultiplied) RGBA8 that present()
// premultiplies and scales for the Shell. Labels in `details` are English; the handler translates them.
namespace eve::img {
using Details = std::vector<std::pair<std::wstring, std::wstring>>;

struct Picture {
    UINT w{}, h{}, channels{};      // size and samples per pixel in the file
    std::vector<BYTE> pixels{};     // w * h * 4 straight RGBA8; empty when only the header was read
    std::wstring format{};          // e.g. L"PCX v5"; shown as "Image format"
    Details details{};              // further label/value rows
    // Decoders of huge images (OpenEXR, textures) may return a reduced copy: `w` x `h` is then the size of `pixels`
    // and `sourceW` x `sourceH` the size in the file (0: the same).
    UINT sourceW{}, sourceH{};
    // Set by decoders that understood the header but cannot show the content (deep images, Basis Universal, too
    // large...): the reason, in English. The handler draws an information card instead of a picture.
    std::wstring undecoded{};
    void allocate(BYTE fill = 255) { pixels.assign(size_t(w) * h * 4, fill); }
    void note(std::wstring label, std::wstring value) { details.emplace_back(std::move(label), std::move(value)); }
};

// Decoders report malformed or unsupported input by throwing Reject; guarded() turns it into a failed Result.
// The messages are translated by images.inc, so keep them to a small fixed set.
struct Reject {
    const char* message;
};
[[noreturn]] inline void reject(const char* message) { throw Reject{message}; }
[[noreturn]] inline void truncated() { reject("Image data is truncated"); }

// Every handler entry point runs through this so that no exception reaches the Shell.
template<class F> auto guarded(F&& body) -> decltype(body()) {
    try {
        return body();
    } catch (const Reject& e) {
        return fail(e.message);
    } catch (const wil::ResultException& e) {
        return fail("Cannot decode the image", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Out of memory while decoding", E_OUTOFMEMORY);
    } catch (const std::exception&) {
        return fail("Unexpected decoder failure");
    }
}

// Premultiplied BGRA bitmap (what the Shell wants) built from straight RGBA8, scaled down to fit `side`.
[[nodiscard]] wil::com_ptr<IWICBitmap> wicBitmap(const Picture& picture);
[[nodiscard]] Bitmap present(const Picture& picture, UINT side);
// "W x H | N channels" plus the translated format and detail rows.
[[nodiscard]] Properties properties(const Document& doc, const Picture& picture);
[[nodiscard]] std::wstring translated(const Document& doc, std::wstring_view english);

// ---- Display transform for linear floating-point data (PFM, Radiance HDR, OpenEXR, float textures) --------------
// sRGB transfer function; NaN and negative values give 0, values above 1 saturate.
[[nodiscard]] BYTE srgb8(float linear) noexcept;
[[nodiscard]] const float* halfTable() noexcept;      // the 65536 half float values, indexed by their bits
[[nodiscard]] inline float halfToFloat(uint16_t half) noexcept { return halfTable()[half]; }
// White is 1.0. When the chosen percentile of the luminance exceeds 4 the image is HDR: it is divided by that
// percentile so that the highlights stay inside the display range instead of clipping.
class Exposure {
    std::vector<float> luminance_;
public:
    void add(float r, float g, float b);    // feed a regular subsample (about 64 K pixels) of the image
    [[nodiscard]] float gain(double percentile);
};
// Size of the subsample step for `count` pixels so that Exposure sees about 64 K of them (always odd).
[[nodiscard]] size_t sampleStep(size_t count) noexcept;
[[nodiscard]] std::wstring exposureText(float gain);

// ---- Decoders. With `decode` false only the header is parsed (dimensions, channels, details). -------------------
[[nodiscard]] Result<Picture> decodePnm(Bytes data, bool decode);      // P1-P6, PAM (P7), PFM (Pf/PF)
[[nodiscard]] Result<Picture> decodeXbm(Bytes data, bool decode);
[[nodiscard]] Result<Picture> decodeXpm(Bytes data, bool decode);      // XPM3 and XPM2
[[nodiscard]] Result<Picture> decodePcx(Bytes data, bool decode);
[[nodiscard]] Result<Picture> decodeRadiance(Bytes data, bool decode);
[[nodiscard]] Result<Picture> decodePsd(Bytes data, bool decode);      // PSD and PSB composite image (by version)

// Decoders of range-read formats: they pull what they need from the document stream. `side` is the size the
// picture will be shown at, so that huge images can be decoded at a reduced size. Defined with ENABLE_EXTRA_CODECS.
[[nodiscard]] Result<Picture> decodeExr(const Document& doc, bool decode, UINT side);
[[nodiscard]] Result<Picture> decodeKtx(const Document& doc, bool decode, UINT side);      // KTX 1.1 and KTX 2.0
}
