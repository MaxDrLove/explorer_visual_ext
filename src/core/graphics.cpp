#include "graphics.h"

namespace eve {
wil::com_ptr<IWICImagingFactory> imaging() {
    return wil::CoCreateInstance<IWICImagingFactory>(CLSID_WICImagingFactory2);
}
Bitmap dib(UINT width, UINT height) {
    THROW_HR_IF(E_INVALIDARG, !width || !height || width > maxSide || height > maxSide);
    BITMAPINFO info{};
    info.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER), .biWidth = static_cast<LONG>(width),
        .biHeight = -static_cast<LONG>(height), .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB};
    void* pixels{};
    wil::unique_hbitmap handle(CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0));
    THROW_HR_IF(E_OUTOFMEMORY, !handle || !pixels);
    return {std::move(handle), width, height, static_cast<BYTE*>(pixels)};
}
Bitmap scale(IWICBitmapSource* source, UINT side) {
    UINT w{}, h{};
    THROW_IF_FAILED(source->GetSize(&w, &h));
    THROW_HR_IF(E_INVALIDARG, !validImage(w, h) || !side || side > maxSide);
    auto wic = imaging();
    wil::com_ptr<IWICBitmapScaler> scaler;
    if (const auto longest = std::max(w, h); longest > side) {
        w = std::max(1u, (w * side + longest / 2) / longest);
        h = std::max(1u, (h * side + longest / 2) / longest);
        THROW_IF_FAILED(wic->CreateBitmapScaler(scaler.put()));
        THROW_IF_FAILED(scaler->Initialize(source, w, h, WICBitmapInterpolationModeFant));
        source = scaler.get();
    }
    wil::com_ptr<IWICFormatConverter> converter;
    THROW_IF_FAILED(wic->CreateFormatConverter(converter.put()));
    THROW_IF_FAILED(converter->Initialize(source, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                          nullptr, 0, WICBitmapPaletteTypeCustom));
    auto out = dib(w, h);
    THROW_IF_FAILED(converter->CopyPixels(nullptr, w * 4, w * h * 4, out.bits));
    return out;
}
Bitmap rgba(std::span<const BYTE> pixels, UINT w, UINT h, UINT side) {
    THROW_HR_IF(E_INVALIDARG, !validImage(w, h) || pixels.size() != size_t(w) * h * 4);
    wil::com_ptr<IWICBitmap> bitmap;
    THROW_IF_FAILED(imaging()->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppRGBA, w * 4,
        w * h * 4, const_cast<BYTE*>(pixels.data()), bitmap.put()));
    return scale(bitmap.get(), side);
}
namespace {
void encodePng(const Bitmap& bitmap, IWICStream* stream) {
    auto wic = imaging();
    wil::com_ptr<IWICBitmapEncoder> encoder;
    THROW_IF_FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put()));
    THROW_IF_FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache));
    wil::com_ptr<IWICBitmapFrameEncode> frame;
    THROW_IF_FAILED(encoder->CreateNewFrame(frame.put(), nullptr));
    THROW_IF_FAILED(frame->Initialize(nullptr));
    const auto w = bitmap.width, h = bitmap.height;
    THROW_IF_FAILED(frame->SetSize(w, h));
    auto format = GUID_WICPixelFormat32bppBGRA;
    THROW_IF_FAILED(frame->SetPixelFormat(&format));
    wil::com_ptr<IWICBitmap> source;
    THROW_IF_FAILED(wic->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppPBGRA,
        w * 4, w * h * 4, bitmap.bits, source.put()));
    wil::com_ptr<IWICBitmapSource> converted;
    THROW_IF_FAILED(WICConvertBitmapSource(format, source.get(), converted.put()));
    THROW_IF_FAILED(frame->WriteSource(converted.get(), nullptr));
    THROW_IF_FAILED(frame->Commit());
    THROW_IF_FAILED(encoder->Commit());
}
}
void writePng(const Bitmap& bitmap, const wchar_t* path) {
    wil::com_ptr<IWICStream> stream;
    THROW_IF_FAILED(imaging()->CreateStream(stream.put()));
    THROW_IF_FAILED(stream->InitializeFromFilename(path, GENERIC_WRITE));
    encodePng(bitmap, stream.get());
}
Buffer pngBytes(const Bitmap& bitmap) {
    wil::com_ptr<IStream> memory;
    THROW_IF_FAILED(CreateStreamOnHGlobal(nullptr, TRUE, memory.put()));
    wil::com_ptr<IWICStream> stream;
    THROW_IF_FAILED(imaging()->CreateStream(stream.put()));
    THROW_IF_FAILED(stream->InitializeFromIStream(memory.get()));
    encodePng(bitmap, stream.get());
    STATSTG stat{};
    THROW_IF_FAILED(memory->Stat(&stat, STATFLAG_NONAME));
    THROW_HR_IF(E_OUTOFMEMORY, stat.cbSize.QuadPart > maxInput);
    Buffer out(static_cast<size_t>(stat.cbSize.QuadPart));
    THROW_IF_FAILED(memory->Seek({}, STREAM_SEEK_SET, nullptr));
    ULONG read{};
    THROW_IF_FAILED(memory->Read(out.data(), static_cast<ULONG>(out.size()), &read));
    THROW_HR_IF(E_FAIL, read != out.size());
    return out;
}
wil::com_ptr<IStream> memoryStream(Bytes bytes) {
    auto input = IByteStream::fromMemory(bytes);
    if (!input) THROW_HR(input.error().hr);
    return (*input)->rewind();
}
wil::com_ptr<IXmlReader> xmlReader(Bytes bytes) {
    wil::com_ptr<IXmlReader> xml;
    THROW_IF_FAILED(CreateXmlReader(IID_PPV_ARGS(xml.put()), nullptr));
    THROW_IF_FAILED(xml->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit));
    THROW_IF_FAILED(xml->SetProperty(XmlReaderProperty_MaxElementDepth, 64));
    THROW_IF_FAILED(xml->SetInput(memoryStream(bytes).get()));
    return xml;
}
namespace {
std::atomic<Theme> currentTheme{Theme::light};
}
void setTheme(Theme theme) noexcept { currentTheme = theme; }
bool lightTheme() {
    switch (currentTheme.load()) {
    case Theme::light: return true;
    case Theme::dark: return false;
    case Theme::automatic: break;
    }
    DWORD light = 1, size = sizeof(light);
    const auto rc = RegGetValueW(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
        RRF_RT_REG_DWORD, nullptr, &light, &size);
    if (rc != ERROR_SUCCESS && rc != ERROR_FILE_NOT_FOUND) log("Cannot read AppsUseLightTheme");
    return rc != ERROR_SUCCESS || light != 0;
}
namespace {
// Direct2D drops its software-rasterizer state when the last factory is released, which costs ~15 ms on the next
// Canvas. One thread-safe factory therefore lives for the whole process; it is deliberately never released so that
// nothing touches d2d1.dll while this DLL or the host process is detaching.
ID2D1Factory* sharedFactory() {
    static ID2D1Factory* const instance = [] {
        ID2D1Factory* created{};
        THROW_IF_FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, &created));
        return created;
    }();
    return instance;
}
}
Canvas::Canvas(UINT width, UINT height) {
    THROW_HR_IF(E_INVALIDARG, !width || !height || width > maxSide || height > maxSide);
    THROW_IF_FAILED(imaging()->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA,
        WICBitmapCacheOnLoad, bitmap_.put()));
    factory = sharedFactory();
    THROW_IF_FAILED(factory->CreateWicBitmapRenderTarget(bitmap_.get(),
        D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96),
        target.put()));
    THROW_IF_FAILED(target->CreateSolidColorBrush(D2D1::ColorF(0u), brush.put()));
    target->BeginDraw();
    target->Clear(D2D1::ColorF(0u, 0.f));
}
void Canvas::fill(D2D1_RECT_F rect, UINT rgb) {
    brush->SetColor(D2D1::ColorF(rgb));
    target->FillRectangle(rect, brush.get());
}
Bitmap Canvas::finish() {
    THROW_IF_FAILED(target->EndDraw());
    UINT w{}, h{};
    THROW_IF_FAILED(bitmap_->GetSize(&w, &h));
    auto out = dib(w, h);
    THROW_IF_FAILED(bitmap_->CopyPixels(nullptr, w * 4, w * h * 4, out.bits));
    return out;
}
}
