#include "media_model.h"
#include "tools.h"
#include <cmath>

// The audio and video page of the Preview pane, drawn with Direct2D and DirectWrite (Segoe UI): a header, the picture area
// (a video's poster or live frame, or an album cover), the transport bar and the facts. Everything that can be clicked is
// reported in PreviewPage::controls, in bitmap pixels.
namespace eve::media {
namespace {
struct Palette {
    UINT page, panel, rule, text, muted, faint, accent, track, stage, warning;
};
constexpr Palette kLight{0xffffff, 0xf6f8fa, 0xd0d7de, 0x24292f, 0x57606a, 0x8c959f, 0x0969da, 0xd0d7de, 0x0d1117, 0xbc4c00};
constexpr Palette kDark{0x0d1117, 0x161b22, 0x30363d, 0xe6edf3, 0x8b949e, 0x6e7681, 0x58a6ff, 0x30363d, 0x010409, 0xdb6d28};

wil::com_ptr<IDWriteTextFormat> textFormat(IDWriteFactory& factory, const std::wstring& locale, float size,
                                           DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT alignment) {
    wil::com_ptr<IDWriteTextFormat> format;
    THROW_IF_FAILED(factory.CreateTextFormat(L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                             DWRITE_FONT_STRETCH_NORMAL, size, locale.c_str(), format.put()));
    THROW_IF_FAILED(format->SetTextAlignment(alignment));
    THROW_IF_FAILED(format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
    THROW_IF_FAILED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
    wil::com_ptr<IDWriteInlineObject> ellipsis;
    THROW_IF_FAILED(factory.CreateEllipsisTrimmingSign(format.get(), ellipsis.put()));
    const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    THROW_IF_FAILED(format->SetTrimming(&trimming, ellipsis.get()));
    return format;
}

std::wstring decimalText(double value, int digits, Language language) {
    auto text = std::format(L"{:.{}f}", value, digits);
    if (text.contains(L'.')) {
        while (text.back() == L'0') text.pop_back();
        if (text.back() == L'.') text.pop_back();
    }
    if (language.french()) std::ranges::replace(text, L'.', L',');
    return text;
}
std::wstring bitrateText(uint64_t bits, Language language) {
    if (bits >= 1'000'000) return decimalText(static_cast<double>(bits) / 1e6, 1, language) + L" Mb/s";
    return decimalText(std::round(static_cast<double>(bits) / 1e3), 0, language) + L" kb/s";
}
std::wstring channelsText(uint32_t channels, Language language) {
    if (channels == 1) return std::wstring(language.text(L"Mono"));
    if (channels == 2) return std::wstring(language.text(L"Stereo"));
    if (channels == 6) return L"5.1";
    if (channels == 8) return L"7.1";
    return std::format(L"{} {}", channels, language.text(L"channels"));
}

class Page {
    const Document& doc_;
    const Model& model_;
    const Palette& colors_;
    Language language_;
    Canvas canvas_;
    ID2D1RenderTarget& target_;
    ID2D1SolidColorBrush& brush_;
    float k_;
    float width_, height_;
    wil::com_ptr<IDWriteTextFormat> title_, headline_, artist_, body_, bodyRight_, clock_, clockRight_, note_, label_;
    std::vector<PreviewControl> controls_;
    RECT video_{};

    [[nodiscard]] float whole(float units) const { return std::round(units * k_); }
    [[nodiscard]] static RECT box(float left, float top, float right, float bottom) {
        return {std::lround(left), std::lround(top), std::lround(right), std::lround(bottom)};
    }
    void text(std::wstring_view value, IDWriteTextFormat& format, D2D1_RECT_F area, UINT rgb, float opacity = 1.f) {
        if (value.empty() || area.right <= area.left) return;
        brush_.SetColor(D2D1::ColorF(rgb, opacity));
        target_.DrawText(value.data(), static_cast<UINT32>(value.size()), &format, area, &brush_,
                         D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    void circle(float x, float y, float radius, UINT rgb, float opacity = 1.f) {
        brush_.SetColor(D2D1::ColorF(rgb, opacity));
        target_.FillEllipse(D2D1::Ellipse({x, y}, radius, radius), &brush_);
    }
    void rule(float y) { canvas_.fill({0, y, width_, y + std::max(1.f, std::round(k_))}, colors_.rule); }
    void polygon(std::initializer_list<D2D1_POINT_2F> points, UINT rgb, float opacity = 1.f) {
        wil::com_ptr<ID2D1PathGeometry> path;
        THROW_IF_FAILED(canvas_.factory->CreatePathGeometry(path.put()));
        wil::com_ptr<ID2D1GeometrySink> sink;
        THROW_IF_FAILED(path->Open(sink.put()));
        bool first = true;
        for (const auto& point : points) {
            if (first) sink->BeginFigure(point, D2D1_FIGURE_BEGIN_FILLED);
            else sink->AddLine(point);
            first = false;
        }
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        THROW_IF_FAILED(sink->Close());
        brush_.SetColor(D2D1::ColorF(rgb, opacity));
        target_.FillGeometry(path.get(), &brush_);
    }

    // ---- glyphs, each centred on (x, y) and `size` tall ------------------------------------------------------------
    void playGlyph(float x, float y, float size, UINT rgb, float opacity = 1.f) {
        const float half = size / 2, wide = size * .86f;
        polygon({{x - wide * .36f, y - half}, {x - wide * .36f, y + half}, {x + wide * .64f, y}}, rgb, opacity);
    }
    void pauseGlyph(float x, float y, float size, UINT rgb) {
        const float bar = size * .3f, gap = size * .22f, half = size / 2;
        canvas_.fill({x - gap / 2 - bar, y - half, x - gap / 2, y + half}, rgb);
        canvas_.fill({x + gap / 2, y - half, x + gap / 2 + bar, y + half}, rgb);
    }
    void speakerGlyph(float x, float y, float size, UINT rgb, float level, bool muted) {
        const float u = size / 16;
        const auto at = [&](float px, float py) { return D2D1::Point2F(x + px * u, y + py * u); };
        polygon({at(-7, -3), at(-3, -3), at(1, -6.5f), at(1, 6.5f), at(-3, 3), at(-7, 3)}, rgb);
        brush_.SetColor(D2D1::ColorF(rgb));
        const float stroke = std::max(1.2f, 1.5f * u);
        if (muted) {
            target_.DrawLine(at(4, -3), at(9, 3), &brush_, stroke);
            target_.DrawLine(at(9, -3), at(4, 3), &brush_, stroke);
            return;
        }
        const auto wave = [&](float reach) {
            wil::com_ptr<ID2D1PathGeometry> path;
            THROW_IF_FAILED(canvas_.factory->CreatePathGeometry(path.put()));
            wil::com_ptr<ID2D1GeometrySink> sink;
            THROW_IF_FAILED(path->Open(sink.put()));
            sink->BeginFigure(at(3.5f, -reach), D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddArc(D2D1::ArcSegment(at(3.5f, reach), D2D1::SizeF((reach + 1) * u, (reach + 1) * u), 0,
                                          D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            THROW_IF_FAILED(sink->Close());
            target_.DrawGeometry(path.get(), &brush_, stroke);
        };
        if (level > 0.01f) wave(3);
        if (level > 0.5f) wave(6);
    }
    void noteGlyph(float x, float y, float size, UINT rgb) {
        const float u = size / 24;
        const auto at = [&](float px, float py) { return D2D1::Point2F(x + (px - 12) * u, y + (py - 12) * u); };
        brush_.SetColor(D2D1::ColorF(rgb));
        target_.FillEllipse(D2D1::Ellipse(at(7, 18), 3.6f * u, 2.8f * u), &brush_);
        target_.FillEllipse(D2D1::Ellipse(at(17, 16), 3.6f * u, 2.8f * u), &brush_);
        target_.FillRectangle(D2D1::RectF(at(9.2f, 5).x, at(9.2f, 5).y, at(10.8f, 5).x, at(10.8f, 18).y), &brush_);
        target_.FillRectangle(D2D1::RectF(at(19.2f, 3).x, at(19.2f, 3).y, at(20.8f, 3).x, at(20.8f, 16).y), &brush_);
        polygon({at(9.2f, 5), at(20.8f, 3), at(20.8f, 7), at(9.2f, 9)}, rgb);
    }
    void filmGlyph(float x, float y, float size, UINT rgb) {
        const float u = size / 24;
        brush_.SetColor(D2D1::ColorF(rgb));
        target_.DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x - 11 * u, y - 8 * u, x + 11 * u, y + 8 * u), 2 * u, 2 * u),
                                     &brush_, std::max(1.5f, 1.6f * u));
        playGlyph(x + .8f * u, y, 9 * u, rgb);
    }

    void picture(const Bitmap& bitmap, float left, float top, float right, float bottom) {
        if (!bitmap.bits || !bitmap.width || !bitmap.height) return;
        wil::com_ptr<ID2D1Bitmap> source;
        THROW_IF_FAILED(target_.CreateBitmap({bitmap.width, bitmap.height}, bitmap.bits, bitmap.width * 4,
            D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96),
            source.put()));
        const float factor = std::min((right - left) / static_cast<float>(bitmap.width),
                                      (bottom - top) / static_cast<float>(bitmap.height));
        const float w = static_cast<float>(bitmap.width) * factor, h = static_cast<float>(bitmap.height) * factor;
        const float x = left + (right - left - w) / 2, y = top + (bottom - top - h) / 2;
        target_.DrawBitmap(source.get(), D2D1::RectF(x, y, x + w, y + h), 1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }

    void header(float bottom) {
        canvas_.fill({0, 0, width_, bottom}, colors_.panel);
        rule(bottom - 1);
        const auto label = iconLabel(doc_.extension);
        const float margin = whole(14), step = whole(22);
        const float chip = std::max(whole(34), whole(9) * static_cast<float>(label.size()) + whole(14));
        const float top = (bottom - step) / 2;
        brush_.SetColor(D2D1::ColorF(iconColor("MediaHandler", doc_.extension)));
        target_.FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(margin, top, margin + chip, top + step), whole(4), whole(4)),
                                     &brush_);
        text(label, *label_, {margin, top, margin + chip, top + step}, 0xffffff);
        const float left = margin * 2 + chip;
        text(headline(doc_, model_), *title_, {left, 0, width_ - margin, bottom}, colors_.text);
    }

    void stageVideo(float top, float bottom) {
        const auto& state = doc_.media;
        canvas_.fill({0, top, width_, bottom}, colors_.stage);
        video_ = box(0, top, width_, bottom);
        const bool frozen = state.mode == PlayerMode::paused || state.mode == PlayerMode::ended;
        const Bitmap& shown = frozen && model_.still.bits ? model_.still : model_.picture;
        if (shown.bits) picture(shown, 0, top, width_, bottom);
        else filmGlyph(width_ / 2, (top + bottom) / 2, std::min(whole(96), (bottom - top) * .5f), 0x6e7681);
        const float mx = width_ / 2, my = (top + bottom) / 2;
        const float radius = std::min(whole(34), std::min(width_, bottom - top) / 4);
        if (state.mode == PlayerMode::loading) {
            const auto message = std::wstring(language_.text(L"Loading…"));
            const float half = whole(48);
            brush_.SetColor(D2D1::ColorF(0x000000, .6f));
            target_.FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(mx - half, my - whole(16), mx + half, my + whole(16)),
                                                           whole(16), whole(16)), &brush_);
            text(message, *note_, {mx - half, my - whole(16), mx + half, my + whole(16)}, 0xffffff);
        } else if (state.mode != PlayerMode::playing && state.playable) {
            circle(mx, my, radius, 0x000000, .62f);
            playGlyph(mx, my, radius * .9f, 0xffffff);
        }
    }

    void stageAudio(float top, float bottom) {
        const float margin = whole(18), gap = whole(16);
        const float room = bottom - top - 2 * gap;
        const float tile = std::max(whole(48), std::min({room, width_ * .34f, whole(210)}));
        const float tileTop = top + (bottom - top - tile) / 2, tileLeft = margin;
        if (model_.picture.bits) {
            canvas_.fill({tileLeft, tileTop, tileLeft + tile, tileTop + tile}, colors_.panel);
            picture(model_.picture, tileLeft, tileTop, tileLeft + tile, tileTop + tile);
        } else {
            brush_.SetColor(D2D1::ColorF(iconColor("MediaHandler", doc_.extension)));
            target_.FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tileLeft, tileTop, tileLeft + tile, tileTop + tile),
                                                           whole(10), whole(10)), &brush_);
            noteGlyph(tileLeft + tile / 2, tileTop + tile / 2, tile * .55f, 0xffffff);
        }
        const auto& tags = model_.facts.tags;
        const float left = tileLeft + tile + gap, right = width_ - margin;
        const float line = whole(26);
        std::wstring title = widen(tags.title), artist = widen(tags.artist.empty() ? tags.albumArtist : tags.artist);
        if (title.empty()) title = std::wstring(language_.text(L"Audio file"));
        std::wstring album = widen(tags.album);
        std::wstring detail;
        for (const auto& part : {tags.year, tags.genre}) {
            if (part.empty()) continue;
            if (!detail.empty()) detail += L" · ";
            detail += widen(part);
        }
        const float lines = static_cast<float>(1 + (!artist.empty()) + (!album.empty()) + (!detail.empty()));
        float y = top + (bottom - top - (lines - 1) * line - whole(34)) / 2;
        text(title, *headline_, {left, y, right, y + whole(34)}, colors_.text);
        y += whole(34);
        if (!artist.empty()) { text(artist, *artist_, {left, y, right, y + line}, colors_.text); y += line; }
        if (!album.empty()) { text(album, *body_, {left, y, right, y + line}, colors_.muted); y += line; }
        if (!detail.empty()) text(detail, *body_, {left, y, right, y + line}, colors_.faint);
    }

    void slider(float left, float right, float mid, double fraction, float radius) {
        const float track = whole(4);
        brush_.SetColor(D2D1::ColorF(colors_.track));
        target_.FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(left, mid - track / 2, right, mid + track / 2),
                                                       track / 2, track / 2), &brush_);
        const float at = left + static_cast<float>(std::clamp(fraction, 0.0, 1.0)) * (right - left);
        if (at > left) {
            brush_.SetColor(D2D1::ColorF(colors_.accent));
            target_.FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(left, mid - track / 2, at, mid + track / 2),
                                                           track / 2, track / 2), &brush_);
        }
        circle(at, mid, radius, colors_.accent);
    }

    void bar(float top, float bottom) {
        const auto& state = doc_.media;
        const float mid = (top + bottom) / 2, margin = whole(16);
        canvas_.fill({0, top, width_, bottom}, colors_.panel);
        rule(top);
        const bool usable = state.playable;
        const bool running = state.mode == PlayerMode::playing || state.mode == PlayerMode::loading;
        const float d = whole(34);
        circle(margin + d / 2, mid, d / 2, usable ? colors_.accent : colors_.faint);
        if (running) pauseGlyph(margin + d / 2, mid, d * .4f, 0xffffff);
        else playGlyph(margin + d / 2, mid, d * .42f, 0xffffff);
        float left = margin + d + whole(12), right = width_ - margin;
        const double length = state.duration > 0 ? state.duration : model_.facts.duration;
        const double at = length > 0 ? std::min(state.position, length) : state.position;
        const float timeWidth = whole(52);
        text(clock(at), *clock_, {left, top, left + timeWidth, bottom}, colors_.muted);
        left += timeWidth + whole(8);
        std::vector<PreviewControl> found;
        if (usable) {
            found.push_back({box(margin - whole(4), top, margin + d + whole(4), bottom), ControlKind::play});
            const float levelWidth = whole(72), speaker = whole(26);
            if (width_ >= whole(480)) {
                const float sliderLeft = right - levelWidth;
                slider(sliderLeft, right, mid, state.muted ? 0.0 : state.volume, whole(5));
                found.push_back({box(sliderLeft - whole(6), top, right + whole(6), bottom), ControlKind::volume});
                right = sliderLeft - whole(8);
            }
            speakerGlyph(right - speaker / 2, mid, whole(18), colors_.muted, state.muted ? 0.f : static_cast<float>(state.volume),
                         state.muted);
            found.push_back({box(right - speaker, top, right + whole(2), bottom), ControlKind::mute});
            right -= speaker + whole(12);
        }
        const float durationWidth = whole(52);
        if (length > 0) text(clock(length), *clockRight_, {right - durationWidth, top, right, bottom}, colors_.muted);
        right -= durationWidth + whole(8);
        if (!usable) {
            const auto message = language_.text(available() ? L"Windows has no decoder for this format"
                                                            : L"Media Foundation is not available on this edition of Windows");
            text(message, *note_, {left, top, width_ - margin, bottom}, colors_.muted);
        } else if (state.mode == PlayerMode::failed) {
            text(language_.text(L"This file cannot be played"), *note_, {left, top, right, bottom}, colors_.warning);
        } else if (right - left > whole(60)) {
            slider(left, right, mid, length > 0 ? at / length : 0.0, whole(6));
            if (length > 0) found.push_back({box(left - whole(6), top, right + whole(6), bottom), ControlKind::seek});
        }
        controls_.insert(controls_.end(), found.begin(), found.end());
    }

    void facts(const std::vector<std::pair<std::wstring, std::wstring>>& rows, size_t shown, size_t columns, float top,
               float rowHeight) {
        const float margin = whole(18), columnWidth = (width_ - 2 * margin) / static_cast<float>(columns);
        const float labelWidth = std::min(whole(108), columnWidth * .42f);
        for (size_t i = 0; i < shown * columns && i < rows.size(); ++i) {
            const float x = margin + columnWidth * static_cast<float>(i % columns);
            const float y = top + rowHeight * static_cast<float>(i / columns);
            text(rows[i].first, *body_, {x, y, x + labelWidth, y + rowHeight}, colors_.faint);
            text(rows[i].second, *body_, {x + labelWidth, y, x + columnWidth - whole(10), y + rowHeight}, colors_.text);
        }
    }

public:
    Page(const Document& doc, const Model& model, Viewport view)
        : doc_(doc), model_(model), colors_(lightTheme() ? kLight : kDark), language_(doc.language),
          canvas_(view.width, view.height), target_(*canvas_.target), brush_(*canvas_.brush),
          k_(static_cast<float>(view.dpi) / 96.f), width_(static_cast<float>(view.width)),
          height_(static_cast<float>(view.height)) {
        wil::com_ptr<IDWriteFactory> dwrite;
        THROW_IF_FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                            reinterpret_cast<IUnknown**>(dwrite.put())));
        const auto locale = language_.locale();
        constexpr auto start = DWRITE_TEXT_ALIGNMENT_LEADING, end = DWRITE_TEXT_ALIGNMENT_TRAILING,
                       middle = DWRITE_TEXT_ALIGNMENT_CENTER;
        constexpr auto normal = DWRITE_FONT_WEIGHT_NORMAL, semibold = DWRITE_FONT_WEIGHT_SEMI_BOLD;
        title_ = textFormat(*dwrite, locale, 14 * k_, semibold, start);
        headline_ = textFormat(*dwrite, locale, 20 * k_, semibold, start);
        artist_ = textFormat(*dwrite, locale, 14 * k_, normal, start);
        body_ = textFormat(*dwrite, locale, 12 * k_, normal, start);
        bodyRight_ = textFormat(*dwrite, locale, 12 * k_, normal, end);
        clock_ = textFormat(*dwrite, locale, 12 * k_, normal, start);
        clockRight_ = textFormat(*dwrite, locale, 12 * k_, normal, end);
        note_ = textFormat(*dwrite, locale, 12 * k_, normal, middle);
        label_ = textFormat(*dwrite, locale, 11 * k_, semibold, middle);
        target_.SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    }

    PreviewPage render() {
        canvas_.fill({0, 0, width_, height_}, colors_.page);
        const float headerHeight = whole(44), barHeight = whole(56), rowHeight = whole(22), pad = whole(16);
        const bool video = model_.fromVideo || model_.facts.video;
        const auto rows = factRows(doc_, model_, video);
        const size_t columns = width_ >= whole(620) ? 2 : 1;
        size_t rowCount = (rows.size() + columns - 1) / columns;
        const float room = height_ - headerHeight - barHeight;
        const float minimum = std::max(whole(110), room * .45f);
        const float cap = video ? std::max(minimum, width_ * .62f) : std::max(minimum, whole(190));
        float factsHeight = rowCount ? static_cast<float>(rowCount) * rowHeight + pad : 0.f;
        float stage = std::clamp(room - factsHeight, minimum, cap);
        if (stage + factsHeight > room) {   // the facts give way to the picture
            const float left = std::max(0.f, room - stage - pad);
            rowCount = std::min(rowCount, static_cast<size_t>(left / rowHeight));
            factsHeight = rowCount ? static_cast<float>(rowCount) * rowHeight + pad : 0.f;
            if (stage + factsHeight > room) stage = std::max(whole(60), room - factsHeight);
        }
        const float stageTop = headerHeight, stageBottom = stageTop + stage, barBottom = stageBottom + barHeight;
        if (video) stageVideo(stageTop, stageBottom);
        else stageAudio(stageTop, stageBottom);
        header(headerHeight);
        bar(stageBottom, barBottom);
        if (rowCount) facts(rows, rowCount, columns, barBottom + pad / 2, rowHeight);
        if (video && doc_.media.playable) controls_.push_back({video_, ControlKind::play});
        PreviewPage page{canvas_.finish()};
        page.controls = std::move(controls_);
        if (video) page.video = video_;
        return page;
    }
};
}

std::wstring headline(const Document& doc, const Model& model) {
    const auto& tags = model.facts.tags;
    const auto title = widen(tags.title);
    const auto artist = widen(tags.artist);
    if (!title.empty() && !artist.empty()) return title + L" — " + artist;
    if (!title.empty()) return title;
    return std::wstring(doc.language.text(model.facts.video ? L"Video file" : L"Audio file"));
}

std::vector<std::pair<std::wstring, std::wstring>> factRows(const Document& doc, const Model& model, bool withTags) {
    const auto& f = model.facts;
    const auto language = doc.language;
    std::vector<std::pair<std::wstring, std::wstring>> rows;
    const auto add = [&](std::wstring_view label, std::wstring value) {
        if (!value.empty()) rows.emplace_back(std::wstring(language.text(label)), std::move(value));
    };
    const double length = model.probed && f.duration <= 0 ? 0 : f.duration;
    if (length > 0) add(L"Duration", clock(length));
    add(L"Format", widen(f.container));
    const UINT w = f.width ? f.width : model.width, h = f.height ? f.height : model.height;
    if (w && h) add(L"Resolution", std::format(L"{} × {}", w, h));
    if (f.frameRate > 0) add(L"Frame rate", decimalText(f.frameRate, 2, language) + L" " + std::wstring(language.text(L"fps")));
    add(L"Video codec", widen(f.videoCodec));
    if (!f.audioCodec.empty() || f.channels) {
        std::wstring audio = widen(f.audioCodec);
        if (f.channels) audio += (audio.empty() ? L"" : L", ") + channelsText(f.channels, language);
        if (f.sampleRate) audio += (audio.empty() ? L"" : L", ") + decimalText(f.sampleRate / 1000.0, 1, language) + L" kHz";
        if (f.bitsPerSample) audio += std::format(L", {}-{}", f.bitsPerSample, language.text(L"bit"));
        add(L"Audio codec", std::move(audio));
    }
    if (f.bitrate) add(L"Bit rate", bitrateText(f.bitrate, language));
    const auto& t = f.tags;
    add(L"Album artist", widen(t.albumArtist == t.artist ? std::string() : t.albumArtist));
    add(L"Composer", widen(t.composer));
    add(L"Track number", widen(t.track));
    if (withTags) {
        add(L"Title", widen(t.title));
        add(L"Artist", widen(t.artist));
        add(L"Album", widen(t.album));
        add(L"Year", widen(t.year));
        add(L"Genre", widen(t.genre));
    }
    add(L"Comment", widen(t.comment));
    if (doc.stream) add(L"Size", sizeText(doc.stream->size(), language));
    return rows;
}

Result<PreviewPage> drawPage(const Document& doc, const Model& model, UINT side) try {
    const auto view = pageSize(doc, side);
    if (!view.width || !view.height || view.width > maxSide || view.height > maxSide) return fail("Invalid page size", E_INVALIDARG);
    Page page(doc, model, view);
    return page.render();
} catch (const wil::ResultException& e) {
    return fail("Cannot draw the media page", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory", E_OUTOFMEMORY);
}

Result<Bitmap> drawThumbnail(const Document& doc, const Model& model, UINT side) try {
    if (!model.picture.bits) return fail("No picture to show", E_NOTIMPL);
    wil::com_ptr<IWICBitmap> source;
    THROW_IF_FAILED(imaging()->CreateBitmapFromMemory(model.picture.width, model.picture.height,
        GUID_WICPixelFormat32bppPBGRA, model.picture.width * 4, model.picture.width * model.picture.height * 4,
        model.picture.bits, source.put()));
    auto bitmap = scale(source.get(), side);
    if (model.fromVideo) {
        // A play mark tells a video from a photograph.
        Canvas canvas(bitmap.width, bitmap.height);
        wil::com_ptr<ID2D1Bitmap> frame;
        THROW_IF_FAILED(canvas.target->CreateBitmap({bitmap.width, bitmap.height}, bitmap.bits, bitmap.width * 4,
            D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96),
            frame.put()));
        canvas.target->DrawBitmap(frame.get());
        const float cx = static_cast<float>(bitmap.width) / 2, cy = static_cast<float>(bitmap.height) / 2;
        const float radius = std::max(10.f, std::min(bitmap.width, bitmap.height) * .16f);
        canvas.brush->SetColor(D2D1::ColorF(0x000000, .58f));
        canvas.target->FillEllipse(D2D1::Ellipse({cx, cy}, radius, radius), canvas.brush.get());
        wil::com_ptr<ID2D1PathGeometry> path;
        THROW_IF_FAILED(canvas.factory->CreatePathGeometry(path.put()));
        wil::com_ptr<ID2D1GeometrySink> sink;
        THROW_IF_FAILED(path->Open(sink.put()));
        const float half = radius * .46f;
        sink->BeginFigure({cx - half * .62f, cy - half}, D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine({cx - half * .62f, cy + half});
        sink->AddLine({cx + half * .95f, cy});
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        THROW_IF_FAILED(sink->Close());
        canvas.brush->SetColor(D2D1::ColorF(0xffffff));
        canvas.target->FillGeometry(path.get(), canvas.brush.get());
        bitmap = canvas.finish();
    }
    stampBadge(bitmap, doc);
    return bitmap;
} catch (const wil::ResultException& e) {
    return fail("Cannot draw the thumbnail", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory", E_OUTOFMEMORY);
}
}
