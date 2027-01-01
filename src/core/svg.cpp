#include "graphics.h"
#include <d3d11.h>
#include <miniz.h>
#include <cmath>

namespace eve {
namespace {
Result<Buffer> inflateSvg(Bytes data) {
    if (data.size() < 18 || octet(data, 2) != 8) return fail("Invalid SVGZ header");
    const auto flags = octet(data, 3);
    const size_t end = data.size() - 8;
    size_t pos = 10;
    if (flags & 0xe0) return fail("Reserved gzip flags");
    if (flags & 4) pos += 2 + number(data, pos, 2, true);
    for (auto flag : {8u, 16u}) if (flags & flag) {
        while (pos < end && octet(data, pos)) ++pos;
        ++pos;
    }
    if (flags & 2) pos += 2;
    const auto length = number(data, end + 4, 4, true);
    if (pos >= end || !length || length > 4 * MiB) return fail("Invalid or oversized SVGZ");
    Buffer out(length);
    if (tinfl_decompress_mem_to_mem(out.data(), length, data.data() + pos, end - pos, 0) != length ||
        mz_crc32(0, reinterpret_cast<const BYTE*>(out.data()), length) != number(data, end, 4, true))
        return fail("Corrupt SVGZ payload");
    return out;
}
struct Svg {
    Buffer inflated;
    UINT width{}, height{};
};
Result<Svg> inspect(const Document& doc) {
    Svg svg;
    Bytes data = doc.data;
    if (doc.extension == ".svgz") {
        auto plain = inflateSvg(data);
        if (!plain) return std::unexpected(plain.error());
        svg.inflated = std::move(*plain);
        data = svg.inflated;
    }
    if (data.size() > 4 * MiB) return fail("SVG exceeds 4 MiB");
    auto xml = xmlReader(data);
    XmlNodeType type{};
    HRESULT hr{};
    unsigned elements{};
    UINT viewWidth{}, viewHeight{};
    while ((hr = xml->Read(&type)) == S_OK) {
        if (type != XmlNodeType_Element) continue;
        const wchar_t* name{};
        THROW_IF_FAILED(xml->GetLocalName(&name, nullptr));
        std::wstring_view tag(name);
        if (++elements > 20000 || (elements == 1 && tag != L"svg") ||
            tag == L"script" || tag == L"image" || tag == L"foreignObject" || tag == L"use")
            return fail("Unsupported SVG element or complexity");
        for (auto a = xml->MoveToFirstAttribute(); a == S_OK; a = xml->MoveToNextAttribute()) {
            const wchar_t* value{};
            THROW_IF_FAILED(xml->GetLocalName(&name, nullptr));
            THROW_IF_FAILED(xml->GetValue(&value, nullptr));
            const std::wstring_view attr(name);
            if (attr == L"href" && *value != L'#') return fail("External SVG reference");
            if (elements == 1 && attr == L"viewBox") {
                for (int i = 0; i < 4; ++i) {
                    while (*value == L',' || iswspace(*value)) ++value;
                    wchar_t* end{};
                    const auto dimension = wcstod(value, &end);
                    if (end == value || !std::isfinite(dimension)) return fail("Invalid SVG viewBox");
                    if (i >= 2 && dimension >= 1 && dimension <= 100000)
                        (i == 2 ? viewWidth : viewHeight) = static_cast<UINT>(dimension);
                    value = end;
                }
            }
            if (elements == 1 && (attr == L"width" || attr == L"height")) {
                wchar_t* tail{};
                double v = wcstod(value, &tail);
                if (v >= 1 && v <= 100000 && (*tail == 0 || std::wstring_view(tail) == L"px"))
                    (attr == L"width" ? svg.width : svg.height) = static_cast<UINT>(v);
            }
        }
        THROW_IF_FAILED(xml->MoveToElement());
    }
    if (FAILED(hr) || !elements) return fail("Invalid SVG XML");
    if (!svg.width && !svg.height) { svg.width = viewWidth; svg.height = viewHeight; }
    return svg;
}
Result<Bitmap> draw(const Document& doc, UINT side, bool preview) {
    if (!side || side > maxSide) return fail("Invalid SVG target size", E_INVALIDARG);
    auto svg = inspect(doc);
    if (!svg) return std::unexpected(svg.error());
    auto stream = memoryStream(svg->inflated.empty() ? Bytes(doc.data) : Bytes(svg->inflated));
    wil::com_ptr<ID3D11Device> d3d;
    THROW_IF_FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr, 0, D3D11_SDK_VERSION, d3d.put(), nullptr, nullptr));
    wil::com_ptr<ID2D1Device> device;
    THROW_IF_FAILED(D2D1CreateDevice(d3d.query<IDXGIDevice>().get(), nullptr, device.put()));
    wil::com_ptr<ID2D1DeviceContext> base;
    THROW_IF_FAILED(device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, base.put()));
    auto dc = base.query<ID2D1DeviceContext5>();
    const float edge = static_cast<float>(side);
    const float w = svg->width && svg->height ? static_cast<float>(svg->width) : edge;
    const float h = svg->width && svg->height ? static_cast<float>(svg->height) : edge;
    wil::com_ptr<ID2D1SvgDocument> document;
    THROW_IF_FAILED(dc->CreateSvgDocument(stream.get(), {w, h}, document.put()));
    auto bitmap = [&](D2D1_BITMAP_OPTIONS flags) {
        wil::com_ptr<ID2D1Bitmap1> b;
        const auto props = D2D1::BitmapProperties1(flags,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        THROW_IF_FAILED(dc->CreateBitmap({side, side}, nullptr, 0, &props, b.put()));
        return b;
    };
    auto target = bitmap(D2D1_BITMAP_OPTIONS_TARGET);
    dc->SetTarget(target.get());
    dc->SetDpi(96, 96);
    dc->BeginDraw();
    dc->Clear(D2D1::ColorF(0xffffff, preview ? 1.f : 0.f));
    if (preview) {
        wil::com_ptr<ID2D1SolidColorBrush> brush;
        THROW_IF_FAILED(dc->CreateSolidColorBrush(D2D1::ColorF(0xeceff2), brush.put()));
        for (int y = 0; y * 12.f < edge; ++y)
            for (float x = (y % 2) * 12.f; x < edge; x += 24)
                dc->FillRectangle({x, y * 12.f, x + 12, y * 12.f + 12}, brush.get());
    }
    const float zoom = edge / std::max(w, h);
    dc->SetTransform(D2D1::Matrix3x2F::Scale(zoom, zoom) *
        D2D1::Matrix3x2F::Translation((edge - w * zoom) / 2, (edge - h * zoom) / 2));
    dc->DrawSvgDocument(document.get());
    THROW_IF_FAILED(dc->EndDraw());
    dc->SetTarget(nullptr);
    auto readback = bitmap(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW);
    THROW_IF_FAILED(readback->CopyFromBitmap(nullptr, target.get(), nullptr));
    auto out = dib(side, side);
    D2D1_MAPPED_RECT mapped{};
    THROW_IF_FAILED(readback->Map(D2D1_MAP_OPTIONS_READ, &mapped));
    for (UINT y = 0; y < side; ++y)
        memcpy(out.bits + y * side * 4, mapped.bits + y * mapped.pitch, side * 4);
    THROW_IF_FAILED(readback->Unmap());
    return out;
}
class VectorSvgHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "VectorSvgHandler"; }
    uint64_t max_size() const noexcept override { return 4 * MiB; }
    std::span<const std::string_view> extensions() const noexcept override {
        static constexpr std::string_view list[]{".svg", ".svgz"};
        return list;
    }
    bool probe(std::string_view ext, Bytes b) const override {
        return ext == ".svgz" ? chars(b).starts_with("\x1f\x8b\x08") :
            chars(b).substr(0, 65536).contains("<svg");
    }
    Result<Bitmap> render_thumbnail(const Document& d, UINT side) const override {
        auto bitmap = draw(d, side, false);
        if (bitmap) stampBadge(*bitmap, d);
        return bitmap;
    }
    Result<Bitmap> render_preview(const Document& d, UINT side) const override { return draw(d, side, true); }
    Result<Properties> read_properties(const Document& doc) const override {
        auto svg = inspect(doc);
        if (!svg) return std::unexpected(svg.error());
        return Properties{.comment = L"SVG", .width = svg->width, .height = svg->height};
    }
};
}
const IFormatHandler& vectorSvg() { static VectorSvgHandler h; return h; }
}
