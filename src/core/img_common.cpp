#include "img_common.h"

namespace eve::img {
std::wstring translated(const Document& doc, std::wstring_view english) {
    return std::wstring(doc.language.text(english));
}

wil::com_ptr<IWICBitmap> wicBitmap(const Picture& p) {
    THROW_HR_IF(E_INVALIDARG, !validImage(p.w, p.h) || p.pixels.size() != size_t(p.w) * p.h * 4);
    wil::com_ptr<IWICBitmap> bitmap;
    THROW_IF_FAILED(imaging()->CreateBitmap(p.w, p.h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand,
                                            bitmap.put()));
    wil::com_ptr<IWICBitmapLock> lock;
    const WICRect all{0, 0, static_cast<INT>(p.w), static_cast<INT>(p.h)};
    THROW_IF_FAILED(bitmap->Lock(&all, WICBitmapLockWrite, lock.put()));
    UINT stride{}, size{};
    BYTE* data{};
    THROW_IF_FAILED(lock->GetStride(&stride));
    THROW_IF_FAILED(lock->GetDataPointer(&size, &data));
    THROW_HR_IF(E_FAIL, size_t(stride) * p.h > size || stride < p.w * 4);
    // Premultiplying here (instead of letting WIC convert straight alpha) keeps the scaler from bleeding the colour
    // of fully transparent pixels into their neighbours.
    for (UINT y = 0; y < p.h; ++y) {
        const BYTE* s = &p.pixels[size_t(y) * p.w * 4];
        BYTE* d = data + size_t(y) * stride;
        for (UINT x = 0; x < p.w; ++x, s += 4, d += 4) {
            const unsigned a = s[3];
            if (a == 255) {
                d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = 255;
            } else {
                d[0] = static_cast<BYTE>((s[2] * a + 127) / 255);
                d[1] = static_cast<BYTE>((s[1] * a + 127) / 255);
                d[2] = static_cast<BYTE>((s[0] * a + 127) / 255);
                d[3] = static_cast<BYTE>(a);
            }
        }
    }
    return bitmap;
}

Bitmap present(const Picture& picture, UINT side) {
    return scale(wicBitmap(picture).get(), side);
}

Properties properties(const Document& doc, const Picture& p) {
    Properties out;
    const UINT w = p.sourceW ? p.sourceW : p.w, h = p.sourceH ? p.sourceH : p.h;
    out.comment = std::format(L"{} x {} | {} {}", w, h, p.channels,
                              doc.language.text(p.channels == 1 ? L"channel" : L"channels"));
    out.width = w;
    out.height = h;
    out.channels = p.channels;
    if (!p.format.empty()) out.details.emplace_back(translated(doc, L"Image format"), translated(doc, p.format));
    for (const auto& [label, value] : p.details)
        out.details.emplace_back(translated(doc, label), translated(doc, value));
    return out;
}

BYTE srgb8(float linear) noexcept {
    static const auto& table = []() -> const auto& {
        static std::array<BYTE, 16385> t{};
        for (size_t i = 0; i < t.size(); ++i) {
            const double x = static_cast<double>(i) / 16384;
            const double s = x <= 0.0031308 ? 12.92 * x : 1.055 * std::pow(x, 1 / 2.4) - 0.055;
            t[i] = static_cast<BYTE>(std::lround(std::clamp(s, 0.0, 1.0) * 255));
        }
        return t;
    }();
    if (!(linear > 0.f)) return 0;
    if (linear >= 1.f) return 255;
    return table[static_cast<size_t>(linear * 16384.f + .5f)];
}

const float* halfTable() noexcept {
    static const auto& table = []() -> const auto& {
        static std::array<float, 65536> t{};
        for (uint32_t i = 0; i < t.size(); ++i) {
            const uint32_t sign = (i & 0x8000u) << 16, exponent = (i >> 10) & 31, mantissa = i & 0x3ffu;
            if (exponent == 0) {
                const float v = std::ldexp(static_cast<float>(mantissa), -24);
                t[i] = (i & 0x8000u) ? -v : v;
            } else if (exponent == 31) {
                t[i] = std::bit_cast<float>(sign | 0x7f800000u | (mantissa << 13));
            } else {
                t[i] = std::bit_cast<float>(sign | ((exponent + 112) << 23) | (mantissa << 13));
            }
        }
        return t;
    }();
    return table.data();
}

void Exposure::add(float r, float g, float b) {
    const float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    if (std::isfinite(y)) luminance_.push_back(std::max(0.f, y));
}

float Exposure::gain(double percentile) {
    if (luminance_.empty()) return 1.f;
    const auto k = static_cast<size_t>(std::clamp(percentile, 0., 1.) * static_cast<double>(luminance_.size() - 1));
    std::nth_element(luminance_.begin(), luminance_.begin() + static_cast<ptrdiff_t>(k), luminance_.end());
    const float p = luminance_[k];
    return p > 4.f ? 1.f / p : 1.f;
}

size_t sampleStep(size_t count) noexcept { return count > 65536 ? (count / 65536) | 1 : 1; }

std::wstring exposureText(float gain) { return std::format(L"\u00f7 {:.3g}", 1.0 / gain); }
}
