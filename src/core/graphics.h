#pragma once
#include "core.h"
#include <d2d1_3.h>
#include <dwrite.h>
#include <xmllite.h>

namespace eve {
wil::com_ptr<IWICImagingFactory> imaging();
Bitmap dib(UINT width, UINT height);
Bitmap scale(IWICBitmapSource* source, UINT side);
Bitmap rgba(std::span<const BYTE> pixels, UINT width, UINT height, UINT side);
void writePng(const Bitmap& bitmap, const wchar_t* path);
Buffer pngBytes(const Bitmap& bitmap);

// Document-style type icons (white page, coloured band, extension label) used as .ico files
// and as a corner badge on thumbnails, like the PDF icon.
Bitmap typeIcon(std::wstring_view label, UINT rgb, UINT side);
Buffer icoFile(std::wstring_view label, UINT rgb);
UINT iconColor(std::string_view handler, std::string_view extension);
std::wstring iconLabel(std::string_view extension);
void stampBadge(Bitmap& base, const Document& doc);
wil::com_ptr<IStream> memoryStream(Bytes bytes);
wil::com_ptr<IXmlReader> xmlReader(Bytes bytes);
bool lightTheme();

class Canvas {
    wil::com_ptr<IWICBitmap> bitmap_;
public:
    wil::com_ptr<ID2D1Factory> factory;
    wil::com_ptr<ID2D1RenderTarget> target;
    wil::com_ptr<ID2D1SolidColorBrush> brush;
    explicit Canvas(UINT side) : Canvas(side, side) {}
    Canvas(UINT width, UINT height);
    void fill(D2D1_RECT_F rect, UINT rgb);
    Bitmap finish();
};
}
