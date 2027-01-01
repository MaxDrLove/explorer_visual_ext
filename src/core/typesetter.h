#pragma once
#include "graphics.h"
#include "syntax.h"
#include <cwctype>

namespace eve {
struct Typesetter {
    using View = std::wstring_view;
    Canvas& canvas;
    wil::com_ptr<IDWriteFactory> factory;
    wil::com_ptr<IDWriteTextFormat> format;
    wil::com_ptr<IDWriteInlineObject> ellipsis;
    enum Ink { plain, faint, keyword, type, string, number, comment, function, property, heading, added, removed, badge, link, inkCount };
    wil::com_ptr<ID2D1SolidColorBrush> inks[inkCount];
    Typesetter(Canvas& c, float size, bool light, Language language) : canvas(c) {
        THROW_IF_FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(factory.put())));
        THROW_IF_FAILED(factory->CreateTextFormat(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, language.locale().c_str(), format.put()));
        THROW_IF_FAILED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
        THROW_IF_FAILED(factory->CreateEllipsisTrimmingSign(format.get(), ellipsis.put()));
        canvas.target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        // The light theme is GitHub's (white page, red keywords, dark blue strings); the dark theme is VS Code Dark+.
        constexpr UINT colors[][inkCount]{
            {0xe1e8f3, 0x90a2be, 0x569cd6, 0x4ec9b0, 0xce9178, 0xb5cea8, 0x6a9955, 0xdcdcaa, 0x9cdcfe, 0x4fc1ff,
             0x7fd28b, 0xff7b72, 0xffffff, 0x58a6ff},
            {0x24292f, 0x8c959f, 0xcf222e, 0x953800, 0x0a3069, 0x0550ae, 0x6e7781, 0x8250df, 0x116329, 0x0550ae,
             0x116329, 0x82071e, 0xffffff, 0x0969da}};
        for (size_t i = 0; i < inkCount; ++i)
            THROW_IF_FAILED(canvas.target->CreateSolidColorBrush(D2D1::ColorF(colors[light][i]), inks[i].put()));
    }
    static Ink ink(syntax::Kind kind) noexcept {
        using K = syntax::Kind;
        switch (kind) {
        case K::keyword: return keyword;
        case K::type: return type;
        case K::string: return string;
        case K::number: return number;
        case K::comment: return comment;
        case K::function: return function;
        case K::property: return property;
        case K::heading: return heading;
        case K::added: return added;
        case K::removed: return removed;
        case K::link: return link;
        case K::muted: return faint;
        default: return plain;
        }
    }
    void draw(View s, float x, float y, float w, float h, Ink color = plain,
              std::span<const syntax::Span> spans = {}, bool trailing = false, bool trim = false) {
        if (s.empty() || w <= 0 || h <= 0) return;
        s = s.substr(0, 320);
        wil::com_ptr<IDWriteTextLayout> layout;
        THROW_IF_FAILED(factory->CreateTextLayout(s.data(), static_cast<UINT>(s.size()),
            format.get(), w, h, layout.put()));
        if (trailing) THROW_IF_FAILED(layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING));
        if (trim) {
            const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            THROW_IF_FAILED(layout->SetTrimming(&trimming, ellipsis.get()));
        }
        for (const auto& span : spans) {
            if (span.start >= s.size()) continue;
            const auto length = std::min<size_t>(span.length, s.size() - span.start);
            THROW_IF_FAILED(layout->SetDrawingEffect(inks[ink(span.kind)].get(),
                {span.start, static_cast<UINT32>(length)}));
        }
        canvas.target->DrawTextLayout({x,y}, layout.get(), inks[color].get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    void extension_badge(std::string_view extension, float edge, float bottom, float font, float step, float margin) {
        std::wstring label(extension.begin() + 1, extension.end());
        for (auto& c : label) c = static_cast<wchar_t>(towupper(c));
        const float x = std::max(0.f, edge - font * (.62f * static_cast<float>(label.size()) + 1));
        canvas.fill({x,bottom,edge,edge}, 0x1968bc);
        draw(label, x + margin, bottom, edge - x, step, badge);
    }
};
}
