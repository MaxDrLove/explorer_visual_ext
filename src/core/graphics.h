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
wil::com_ptr<IStream> memoryStream(Bytes bytes);
wil::com_ptr<IXmlReader> xmlReader(Bytes bytes);
bool lightTheme();

class Canvas {
    wil::com_ptr<IWICBitmap> bitmap_;
public:
    wil::com_ptr<ID2D1Factory> factory;
    wil::com_ptr<ID2D1RenderTarget> target;
    wil::com_ptr<ID2D1SolidColorBrush> brush;
    explicit Canvas(UINT side);
    void fill(D2D1_RECT_F rect, UINT rgb);
    Bitmap finish();
};
}
