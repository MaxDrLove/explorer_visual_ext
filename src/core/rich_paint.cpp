#include "graphics.h"
#include "rich_layout.h"
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <map>
#include <optional>
#include <tuple>

// Paints the visible part of a laid-out page with Direct2D: backgrounds, borders, list markers, text (through
// DirectWrite), images, placeholders and syntax-coloured code. Only boxes that touch the visible band are drawn.
namespace eve::rich {
namespace {
using layout::styleOf;

constexpr size_t kBlockLines = 64;   // lexer checkpoint spacing and the most code lines shaped at once
constexpr float kFar = 1e5f;         // layout width of text that never wraps

[[nodiscard]] constexpr Argb withAlpha(Argb color, uint32_t alpha) noexcept { return (alpha << 24) | (color & 0x00FFFFFFu); }
[[nodiscard]] constexpr uint32_t alphaOf(Argb color) noexcept { return color >> 24; }

[[nodiscard]] float luminance(Argb color) noexcept {
    const auto channel = [&](int shift) { return static_cast<float>((color >> shift) & 0xFFu) / 255.f; };
    return .2126f * channel(16) + .7152f * channel(8) + .0722f * channel(0);
}

struct Palette {
    Argb keyword, type, string, number, comment, function, property, heading, added, removed, addedTint, removedTint;
};
constexpr Palette kLightCode{0xFFCF222E, 0xFF953800, 0xFF0A3069, 0xFF0550AE, 0xFF6E7781, 0xFF8250DF,
                             0xFF116329, 0xFF0550AE, 0xFF116329, 0xFF82071E, 0xFFE6FFEC, 0xFFFFEBE9};
constexpr Palette kDarkCode{0xFFFF7B72, 0xFFFFA657, 0xFFA5D6FF, 0xFF79C0FF, 0xFF8B949E, 0xFFD2A8FF,
                            0xFF7EE787, 0xFF79C0FF, 0xFF7EE787, 0xFFFFA198, 0xFF12261E, 0xFF2D1214};

[[nodiscard]] Argb codeColor(syntax::Kind kind, Argb plain, const Palette& palette) noexcept {
    switch (kind) {
    case syntax::Kind::keyword: return palette.keyword;
    case syntax::Kind::type: return palette.type;
    case syntax::Kind::string: return palette.string;
    case syntax::Kind::number: return palette.number;
    case syntax::Kind::comment: return palette.comment;
    case syntax::Kind::function: return palette.function;
    case syntax::Kind::property: return palette.property;
    case syntax::Kind::heading: return palette.heading;
    case syntax::Kind::added: return palette.added;
    case syntax::Kind::removed: return palette.removed;
    default: return plain;
    }
}

// Pushed clips and layers, popped in reverse order when the scope ends (also when an exception unwinds).
class Scope {
public:
    explicit Scope(ID2D1RenderTarget* target) noexcept : target_(target) {}
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
    ~Scope() {
        for (auto it = kinds_.rbegin(); it != kinds_.rend(); ++it) {
            if (*it) target_->PopLayer();
            else target_->PopAxisAlignedClip();
        }
    }
    void clip(const D2D1_RECT_F& rect) {
        target_->PushAxisAlignedClip(rect, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        kinds_.push_back(false);
    }
    void layer(ID2D1Geometry* mask, float opacity) {
        wil::com_ptr<ID2D1Layer> layer;
        THROW_IF_FAILED(target_->CreateLayer(nullptr, layer.put()));
        const D2D1_LAYER_PARAMETERS parameters =
            D2D1::LayerParameters(D2D1::InfiniteRect(), mask, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), opacity);
        target_->PushLayer(&parameters, layer.get());
        layers_.push_back(std::move(layer));
        kinds_.push_back(true);
    }
private:
    ID2D1RenderTarget* target_;
    std::vector<bool> kinds_;
    std::vector<wil::com_ptr<ID2D1Layer>> layers_;
};

// Applies `extra` on top of the current transform until the end of the scope.
class TransformScope {
public:
    TransformScope(ID2D1RenderTarget* target, const D2D1_MATRIX_3X2_F& extra) noexcept : target_(target) {
        target_->GetTransform(&saved_);
        target_->SetTransform(extra * saved_);
    }
    TransformScope(const TransformScope&) = delete;
    TransformScope& operator=(const TransformScope&) = delete;
    ~TransformScope() { target_->SetTransform(saved_); }
private:
    ID2D1RenderTarget* target_;
    D2D1_MATRIX_3X2_F saved_{};
};

// Hyperlink areas collected for one page; a page with more than this is a link farm, and the rest stay inert.
constexpr size_t kMaxLinks = 4096;

class Painter {
public:
    Painter(const Page& page, ID2D1RenderTarget* target, float top, float bottom, std::vector<PreviewLink>* links)
        : page_(page), target_(target), brushes_(target), links_(links), top_(top), bottom_(bottom), scale_(page.scale) {
        target_->GetFactory(factory_.put());
    }

    void paint(const Box& box, float x, float y) {
        if (box.kind == BoxKind::paragraph) {
            paintParagraph(box, x, y);
            return;
        }
        const Style& style = styleOf(box);
        // A box with a fixed height may let its content overflow, so only the children may be culled then.
        const bool overflowing = style.height.set && !style.clip;
        if (!overflowing && (y > bottom_ || y + box.height < top_)) return;
        Scope scope(target_);
        if (style.opacity < 1.f) scope.layer(nullptr, std::clamp(style.opacity, 0.f, 1.f));
        const float radius = cornerRadius(box, style);
        const D2D1_RECT_F edge = snapped(x, y, box.width, box.height);
        if (!box.hidden) {
            paintBackground(box, style, edge, radius);
            paintBorders(box, style, edge, radius);
        }
        if (box.kind == BoxKind::replaced) {
            if (!box.hidden) guarded([&] { paintReplaced(box, style, x, y, radius); });
            return;
        }
        if (box.kind == BoxKind::code) {
            if (!box.hidden) guarded([&] { paintCode(box, style, edge, x, y); });
            return;
        }
        if (box.marker && !box.hidden) guarded([&] { paintMarker(box, style, x, y); });
        if (style.clip) clipToPadding(scope, box, edge, radius);
        const float cx = x + box.contentLeft(), cy = y + box.contentTop();
        for (const auto& child : box.children) paint(*child, cx + child->x, cy + child->y);
    }

private:
    template <class F>
    void guarded(F&& body) const {
        try {
            body();
        } catch (...) {
        }
    }

    [[nodiscard]] ID2D1SolidColorBrush* brush(Argb color) { return brushes_.get(color); }

    // The border box on whole device pixels: neighbouring boxes meet without seams and 1 px borders stay crisp.
    [[nodiscard]] static D2D1_RECT_F snapped(float x, float y, float width, float height) noexcept {
        D2D1_RECT_F rect{std::round(x), std::round(y), std::round(x + width), std::round(y + height)};
        if (width > 0.f && rect.right <= rect.left) rect.right = rect.left + 1.f;
        if (height > 0.f && rect.bottom <= rect.top) rect.bottom = rect.top + 1.f;
        return rect;
    }
    [[nodiscard]] float cornerRadius(const Box& box, const Style& style) const noexcept {
        if (style.radius <= 0) return 0.f;
        const float shortest = std::min(box.width, box.height);
        const float radius = style.radiusPct ? shortest * style.radius * .01f : style.radius * scale_;
        return std::clamp(radius, 0.f, shortest * .5f);
    }

    void fillRect(const D2D1_RECT_F& rect, Argb color, float radius = 0) {
        if (alphaOf(color) == 0 || rect.right <= rect.left || rect.bottom <= rect.top) return;
        if (radius > .5f) target_->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), brush(color));
        else target_->FillRectangle(rect, brush(color));
    }

    void paintBackground(const Box& box, const Style& style, const D2D1_RECT_F& edge, float radius) {
        if (box.kind == BoxKind::replaced && alphaOf(style.background) == 0) return;
        fillRect(edge, style.background, radius);
    }

    // Round caps and joins, for glyph strokes.
    [[nodiscard]] ID2D1StrokeStyle* rounded() {
        if (!rounded_) {
            D2D1_STROKE_STYLE_PROPERTIES properties = D2D1::StrokeStyleProperties();
            properties.startCap = properties.endCap = properties.dashCap = D2D1_CAP_STYLE_ROUND;
            properties.lineJoin = D2D1_LINE_JOIN_ROUND;
            THROW_IF_FAILED(factory_->CreateStrokeStyle(properties, nullptr, 0, rounded_.put()));
        }
        return rounded_.get();
    }

    // Dotted lines of thin borders are square dots (crisp on the pixel grid); dashes follow the usual 3:2 / 2:1 rhythm.
    [[nodiscard]] ID2D1StrokeStyle* stroke(LineStyle line, float width) {
        const bool thin = width < 3.f * scale_;
        const size_t slot = line == LineStyle::dotted ? (thin ? 0 : 1) : (thin ? 2 : 3);
        if (!strokes_[slot]) {
            D2D1_STROKE_STYLE_PROPERTIES properties = D2D1::StrokeStyleProperties();
            if (line == LineStyle::dotted && !thin) {
                properties.startCap = properties.endCap = properties.dashCap = D2D1_CAP_STYLE_ROUND;
                properties.dashStyle = D2D1_DASH_STYLE_DOT;
                THROW_IF_FAILED(factory_->CreateStrokeStyle(properties, nullptr, 0, strokes_[slot].put()));
            } else {
                static constexpr float kSquare[] = {1.f, 1.f}, kThin[] = {3.f, 2.f}, kThick[] = {2.f, 1.f};
                const float* dashes = line == LineStyle::dotted ? kSquare : thin ? kThin : kThick;
                properties.startCap = properties.endCap = properties.dashCap = D2D1_CAP_STYLE_FLAT;
                properties.dashStyle = D2D1_DASH_STYLE_CUSTOM;
                THROW_IF_FAILED(factory_->CreateStrokeStyle(properties, dashes, 2, strokes_[slot].put()));
            }
        }
        return strokes_[slot].get();
    }

    void paintSide(int side, LineStyle line, Argb color, const D2D1_RECT_F& rect, float width) {
        if (alphaOf(color) == 0 || width <= 0) return;
        if (line == LineStyle::solid || (line == LineStyle::doubled && width < 3.f)) {
            fillRect(rect, color);
            return;
        }
        const bool horizontal = side == 0 || side == 2;
        if (line == LineStyle::doubled) {
            const float band = std::max(1.f, std::floor(width / 3.f));
            for (int k = 0; k < 2; ++k) {
                D2D1_RECT_F part = rect;
                const float offset = k == 0 ? 0.f : width - band;
                if (horizontal) { part.top = rect.top + offset; part.bottom = part.top + band; }
                else { part.left = rect.left + offset; part.right = part.left + band; }
                fillRect(part, color);
            }
            return;
        }
        const D2D1_POINT_2F from = horizontal ? D2D1::Point2F(rect.left, (rect.top + rect.bottom) * .5f) : D2D1::Point2F((rect.left + rect.right) * .5f, rect.top);
        const D2D1_POINT_2F to = horizontal ? D2D1::Point2F(rect.right, from.y) : D2D1::Point2F(from.x, rect.bottom);
        target_->DrawLine(from, to, brush(color), width, stroke(line, width));
    }

    void paintBorders(const Box& box, const Style& style, const D2D1_RECT_F& edge, float radius) {
        const float* w = box.border;
        if (w[0] <= 0 && w[1] <= 0 && w[2] <= 0 && w[3] <= 0) return;
        Argb color[4];
        for (int i = 0; i < 4; ++i) color[i] = style.borderColor[i] == kCurrentColor ? style.color : style.borderColor[i];
        const bool uniform = w[0] == w[1] && w[1] == w[2] && w[2] == w[3] && style.borderStyle[0] == style.borderStyle[1] &&
                             style.borderStyle[1] == style.borderStyle[2] && style.borderStyle[2] == style.borderStyle[3] &&
                             color[0] == color[1] && color[1] == color[2] && color[2] == color[3];
        if (uniform && radius > .5f && style.borderStyle[0] == LineStyle::solid) {
            const float half = w[0] * .5f, inner = std::max(0.f, radius - half);
            target_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(edge.left + half, edge.top + half, edge.right - half, edge.bottom - half), inner, inner),
                                          brush(color[0]), w[0]);
            return;
        }
        const D2D1_RECT_F sides[4] = {
            D2D1::RectF(edge.left, edge.top, edge.right, edge.top + w[0]),
            D2D1::RectF(edge.right - w[1], edge.top + w[0], edge.right, edge.bottom - w[2]),
            D2D1::RectF(edge.left, edge.bottom - w[2], edge.right, edge.bottom),
            D2D1::RectF(edge.left, edge.top + w[0], edge.left + w[3], edge.bottom - w[2]),
        };
        for (int side = 0; side < 4; ++side) paintSide(side, style.borderStyle[side], color[side], sides[side], w[side]);
    }

    void clipToPadding(Scope& scope, const Box& box, const D2D1_RECT_F& edge, float radius) {
        const D2D1_RECT_F area = D2D1::RectF(edge.left + box.border[3], edge.top + box.border[0], edge.right - box.border[1], edge.bottom - box.border[2]);
        if (radius > .5f) {
            wil::com_ptr<ID2D1RoundedRectangleGeometry> mask;
            const float inner = std::max(0.f, radius - std::max({box.border[0], box.border[1], box.border[2], box.border[3]}));
            THROW_IF_FAILED(factory_->CreateRoundedRectangleGeometry(D2D1::RoundedRect(area, inner, inner), mask.put()));
            scope.layer(mask.get(), 1.f);
        } else {
            scope.clip(area);
        }
    }

    // ------------------------------------------------------------------------------------------ text
    void paintParagraph(const Box& box, float x, float y) {
        if (box.hidden || !box.paragraph || y > bottom_ || y + box.height < top_) return;
        guarded([&] {
            const Paragraph& paragraph = *box.paragraph;
            const text::Shaped shaped = text::shape(paragraph.ifc, box.width);
            if (!shaped.layout) return;
            const auto objects = text::draw(brushes_, paragraph.ifc, shaped.layout.get(), x, y);
            if (links_ && !paragraph.ifc.links.empty()) collectLinks(paragraph.ifc, shaped.layout.get(), x, y);
            const size_t count = std::min(objects.size(), paragraph.items.size());
            for (size_t i = 0; i < count; ++i) {
                const Box* inner = paragraph.items[i].box.get();
                const D2D1_RECT_F& rect = objects[i];
                if (!inner || (rect.right <= rect.left && rect.bottom <= rect.top)) continue;
                // DirectWrite shrinks an object that is wider than its line; the content is scaled the same way.
                const float outer = inner->width + inner->margin[1] + inner->margin[3];
                const float factor = outer > 1.f ? (rect.right - rect.left) / outer : 1.f;
                const float left = rect.left + inner->margin[3], top = rect.top + inner->margin[0];
                if (factor >= .999f || factor <= 0.f) {
                    paint(*inner, left, top);
                    continue;
                }
                const TransformScope shrink(target_, D2D1::Matrix3x2F::Scale(factor, factor, D2D1::Point2F(rect.left, rect.top)));
                paint(*inner, left, top);
            }
        });
    }

    // The areas of a painted paragraph's links in the pixels of the bitmap: the target's current transform only scales
    // and shifts, so two opposite corners are enough.
    void collectLinks(const text::Ifc& ifc, IDWriteTextLayout* layout, float x, float y) {
        if (links_->size() >= kMaxLinks) return;
        D2D1_MATRIX_3X2_F m{};
        target_->GetTransform(&m);
        for (const auto& [index, box] : text::linkBoxes(ifc, layout, kMaxLinks - links_->size())) {
            const float ax = (x + box.left) * m._11 + (y + box.top) * m._21 + m._31;
            const float ay = (x + box.left) * m._12 + (y + box.top) * m._22 + m._32;
            const float bx = (x + box.right) * m._11 + (y + box.bottom) * m._21 + m._31;
            const float by = (x + box.right) * m._12 + (y + box.bottom) * m._22 + m._32;
            links_->push_back({RECT{static_cast<LONG>(std::floor(std::min(ax, bx))), static_cast<LONG>(std::floor(std::min(ay, by))),
                                    static_cast<LONG>(std::ceil(std::max(ax, bx))), static_cast<LONG>(std::ceil(std::max(ay, by)))},
                               ifc.links[index].target});
        }
    }

    [[nodiscard]] text::Ifc labelOf(const std::wstring& label, const Style& style, float size, Argb color) const {
        text::Ifc ifc;
        ifc.text = label;
        ifc.family = style.family;
        ifc.size = size;
        ifc.wrap = false;
        ifc.runs.push_back({0, static_cast<uint32_t>(label.size()), style.family, size, 400, false, false, false, 0.f, color});
        return ifc;
    }

    // `label` cut to fit `limit` px, with an ellipsis when it does not.
    [[nodiscard]] std::wstring fitted(const std::wstring& label, const Style& style, float size, float limit) const {
        auto width = [&](const std::wstring& candidate) {
            text::Ifc ifc = labelOf(candidate, style, size, 0xFF000000);
            return text::intrinsic(ifc).maxWidth;
        };
        if (width(label) <= limit) return label;
        size_t low = 0, high = label.size();
        while (low < high) {
            const size_t middle = (low + high + 1) / 2;
            if (width(label.substr(0, middle) + L'\u2026') <= limit) low = middle;
            else high = middle - 1;
        }
        return low == 0 ? std::wstring() : label.substr(0, low) + L'\u2026';
    }

    void drawLabel(const std::wstring& label, const Style& style, float size, Argb color, float left, float centreY, float limit, bool centred) {
        if (label.empty() || limit < 6.f * scale_) return;
        const std::wstring shown = fitted(label, style, size, limit);
        if (shown.empty()) return;
        text::Ifc ifc = labelOf(shown, style, size, color);
        const float natural = text::intrinsic(ifc).maxWidth;
        const text::Shaped shaped = text::shape(ifc, natural + 2.f);
        if (!shaped.layout) return;
        const float offset = centred ? std::max(0.f, (limit - natural) * .5f) : 0.f;
        (void)text::draw(brushes_, ifc, shaped.layout.get(), left + offset, centreY - shaped.height * .5f);
    }

    // ------------------------------------------------------------------------------------------ list markers
    void paintMarker(const Box& box, const Style& style, float x, float y) {
        const Marker& marker = *box.marker;
        const float em = style.fontSize * scale_;
        const float baseline = y + (box.baseline >= 0 ? box.baseline : box.contentTop() + em);
        const Argb ink = style.color;
        if (marker.task) {
            const float size = std::max(10.f * scale_, em * .98f);
            paintCheck(false, marker.checked, x - size - em * .42f, baseline - size * .86f, size);
            return;
        }
        switch (marker.type) {
        case ListType::none: return;
        case ListType::disc:
        case ListType::circle:
        case ListType::square: {
            const float diameter = std::max(3.5f * scale_, em * .36f);
            const float cx = x - em * .82f, cy = baseline - em * .34f;
            if (marker.type == ListType::disc) {
                target_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), diameter * .5f, diameter * .5f), brush(ink));
            } else if (marker.type == ListType::circle) {
                const float line = std::max(1.f, diameter * .16f);
                target_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), diameter * .5f - line * .5f, diameter * .5f - line * .5f), brush(ink), line);
            } else {
                const float half = diameter * .45f;
                target_->FillRectangle(D2D1::RectF(cx - half, cy - half, cx + half, cy + half), brush(ink));
            }
            return;
        }
        case ListType::disclosure: {
            const float width = em * .62f, height = width * .56f;
            const float left = x + box.border[3] + em * .2f, cy = baseline - em * .3f;
            const auto triangle = path({D2D1::Point2F(left, cy - height * .5f), D2D1::Point2F(left + width, cy - height * .5f),
                                        D2D1::Point2F(left + width * .5f, cy + height * .5f)}, true);
            target_->FillGeometry(triangle.get(), brush(withAlpha(ink, 0xCC)));
            return;
        }
        default: break;
        }
        if (marker.text.empty()) return;
        text::Ifc ifc;
        ifc.text = marker.text;
        ifc.family = style.family;
        ifc.size = em;
        ifc.weight = style.weight;
        ifc.italic = style.italic;
        ifc.wrap = false;
        ifc.runs.push_back({0, static_cast<uint32_t>(marker.text.size()), style.family, em, style.weight, style.italic, false, false, 0.f, ink});
        const text::Shaped shaped = text::shape(ifc, kFar);
        if (!shaped.layout) return;
        (void)text::draw(brushes_, ifc, shaped.layout.get(), x - em * .4f - shaped.width, baseline - shaped.firstBaseline);
    }

    // ------------------------------------------------------------------------------------------ shapes
    [[nodiscard]] wil::com_ptr<ID2D1PathGeometry> path(std::initializer_list<D2D1_POINT_2F> points, bool closed) {
        wil::com_ptr<ID2D1PathGeometry> geometry;
        THROW_IF_FAILED(factory_->CreatePathGeometry(geometry.put()));
        wil::com_ptr<ID2D1GeometrySink> sink;
        THROW_IF_FAILED(geometry->Open(sink.put()));
        auto it = points.begin();
        sink->BeginFigure(*it, closed ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
        for (++it; it != points.end(); ++it) sink->AddLine(*it);
        sink->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
        THROW_IF_FAILED(sink->Close());
        return geometry;
    }

    void paintCheck(bool radio, bool checked, float x, float y, float size) {
        const Argb accent = page_.dark ? 0xFF1F6FEB : 0xFF0969DA;
        const Argb face = page_.dark ? 0xFF0D1117 : 0xFFFFFFFF;
        const Argb edge = page_.dark ? 0xFF8B949E : 0xFF6E7781;
        const float line = std::max(1.f, std::round(scale_)), half = line * .5f;
        if (radio) {
            const auto circle = D2D1::Ellipse(D2D1::Point2F(x + size * .5f, y + size * .5f), size * .5f - half, size * .5f - half);
            target_->FillEllipse(circle, brush(checked ? accent : face));
            target_->DrawEllipse(circle, brush(checked ? accent : edge), line);
            if (checked) target_->FillEllipse(D2D1::Ellipse(circle.point, size * .2f, size * .2f), brush(0xFFFFFFFF));
            return;
        }
        const auto box = D2D1::RoundedRect(D2D1::RectF(x + half, y + half, x + size - half, y + size - half), 2.f * scale_, 2.f * scale_);
        target_->FillRoundedRectangle(box, brush(checked ? accent : face));
        target_->DrawRoundedRectangle(box, brush(checked ? accent : edge), line);
        if (checked) {
            const auto tick = path({D2D1::Point2F(x + size * .24f, y + size * .53f), D2D1::Point2F(x + size * .43f, y + size * .72f),
                                    D2D1::Point2F(x + size * .77f, y + size * .30f)}, false);
            target_->DrawGeometry(tick.get(), brush(0xFFFFFFFF), std::max(1.5f * scale_, size * .14f), rounded());
        }
    }

    void paintGlyph(Glyph glyph, float left, float top, float size, Argb color) {
        const float u = size / 16.f;
        const float line = std::max(1.f, 1.3f * u);
        ID2D1SolidColorBrush* ink = brush(color);
        ID2D1StrokeStyle* joined = rounded();
        const auto P = [&](float px, float py) { return D2D1::Point2F(left + px * u, top + py * u); };
        const auto frame = [&](float l, float t, float r, float b, float radius) {
            const float half = line * .5f;
            target_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(left + l * u + half, top + t * u + half, left + r * u - half, top + b * u - half),
                                                            radius * u, radius * u), ink, line);
        };
        switch (glyph) {
        case Glyph::picture:
            frame(1, 2, 15, 14, 2);
            target_->FillEllipse(D2D1::Ellipse(P(5.4f, 6.2f), 1.5f * u, 1.5f * u), ink);
            target_->DrawGeometry(path({P(2.6f, 12.4f), P(6.4f, 8.6f), P(9.0f, 11.2f), P(11.2f, 8.4f), P(13.4f, 12.4f)}, false).get(), ink, line, joined);
            break;
        case Glyph::video:
            frame(1, 3, 15, 13, 2);
            target_->FillGeometry(path({P(6.6f, 5.6f), P(6.6f, 10.4f), P(10.6f, 8.0f)}, true).get(), ink);
            break;
        case Glyph::audio:
            target_->FillGeometry(path({P(2.0f, 6.0f), P(5.0f, 6.0f), P(8.6f, 2.8f), P(8.6f, 13.2f), P(5.0f, 10.0f), P(2.0f, 10.0f)}, true).get(), ink);
            target_->DrawGeometry(path({P(10.6f, 5.8f), P(11.6f, 8.0f), P(10.6f, 10.2f)}, false).get(), ink, line, joined);
            target_->DrawGeometry(path({P(12.2f, 4.2f), P(13.8f, 8.0f), P(12.2f, 11.8f)}, false).get(), ink, line, joined);
            break;
        case Glyph::frame:
            frame(1, 2, 15, 14, 2);
            target_->DrawLine(P(1.5f, 5.6f), P(14.5f, 5.6f), ink, line);
            break;
        case Glyph::canvas:
            frame(1, 2, 15, 14, 2);
            target_->DrawLine(P(4.0f, 11.6f), P(11.6f, 4.4f), ink, line, joined);
            break;
        case Glyph::graphic:
            target_->DrawGeometry(path({P(8.0f, 1.8f), P(14.2f, 8.0f), P(8.0f, 14.2f), P(1.8f, 8.0f)}, true).get(), ink, line, joined);
            target_->FillEllipse(D2D1::Ellipse(P(8.0f, 8.0f), 1.7f * u, 1.7f * u), ink);
            break;
        default:
            frame(1.5f, 1.5f, 14.5f, 14.5f, 2);
            target_->DrawLine(P(5.0f, 5.0f), P(11.0f, 11.0f), ink, line, joined);
            target_->DrawLine(P(11.0f, 5.0f), P(5.0f, 11.0f), ink, line, joined);
            break;
        }
    }

    // ------------------------------------------------------------------------------------------ replaced elements
    void paintReplaced(const Box& box, const Style& style, float x, float y, float radius) {
        const ReplacedInfo& info = *box.replaced;
        // Snapped like the box edges: a bitmap drawn at a fractional position would be resampled and look soft.
        const D2D1_RECT_F area = snapped(x + box.contentLeft(), y + box.contentTop(), box.width - box.contentLeft() - box.border[1] - box.padding[1],
                                         box.height - box.contentTop() - box.border[2] - box.padding[2]);
        const float width = area.right - area.left, height = area.bottom - area.top;
        if (width <= .5f || height <= .5f) return;
        switch (info.kind) {
        case ReplacedInfo::Kind::image: paintImage(info, area, radius); break;
        case ReplacedInfo::Kind::checkbox: paintCheck(false, info.checked, area.left, area.top, std::min(width, height)); break;
        case ReplacedInfo::Kind::radio: paintCheck(true, info.checked, area.left, area.top, std::min(width, height)); break;
        default: paintPlaceholder(info, style, area, radius); break;
        }
    }

    [[nodiscard]] wil::com_ptr<ID2D1Bitmap> bitmapFor(const Image& image, UINT width, UINT height) {
        const auto key = std::make_tuple(&image, width, height);
        if (const auto it = bitmaps_.find(key); it != bitmaps_.end()) return it->second;
        const BYTE* pixels = image.pixels.data();
        std::vector<BYTE> scaled;
        UINT w = image.width, h = image.height;
        const bool shrink = static_cast<uint64_t>(w) * 2 > static_cast<uint64_t>(width) * 3 || static_cast<uint64_t>(h) * 2 > static_cast<uint64_t>(height) * 3;
        if (shrink && width > 0 && height > 0) {
            const auto factory = imaging();
            wil::com_ptr<IWICBitmap> source;
            THROW_IF_FAILED(factory->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppPBGRA, w * 4, static_cast<UINT>(image.pixels.size()),
                                                             const_cast<BYTE*>(pixels), source.put()));
            wil::com_ptr<IWICBitmapScaler> scaler;
            THROW_IF_FAILED(factory->CreateBitmapScaler(scaler.put()));
            THROW_IF_FAILED(scaler->Initialize(source.get(), width, height, WICBitmapInterpolationModeFant));
            scaled.resize(static_cast<size_t>(width) * height * 4);
            THROW_IF_FAILED(scaler->CopyPixels(nullptr, width * 4, static_cast<UINT>(scaled.size()), scaled.data()));
            pixels = scaled.data();
            w = width;
            h = height;
        }
        wil::com_ptr<ID2D1Bitmap> bitmap;
        THROW_IF_FAILED(target_->CreateBitmap(D2D1::SizeU(w, h), pixels, w * 4,
                                              D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), bitmap.put()));
        bitmaps_.emplace(key, bitmap);
        return bitmap;
    }

    void paintImage(const ReplacedInfo& info, const D2D1_RECT_F& area, float radius) {
        if (!info.image || info.image->width == 0 || info.image->height == 0) return;
        const float width = area.right - area.left, height = area.bottom - area.top;
        const auto bitmap = bitmapFor(*info.image, static_cast<UINT>(std::max(1.f, std::round(width))), static_cast<UINT>(std::max(1.f, std::round(height))));
        Scope scope(target_);
        if (radius > .5f) {
            wil::com_ptr<ID2D1RoundedRectangleGeometry> mask;
            THROW_IF_FAILED(factory_->CreateRoundedRectangleGeometry(D2D1::RoundedRect(area, radius, radius), mask.put()));
            scope.layer(mask.get(), 1.f);
        }
        target_->DrawBitmap(bitmap.get(), area, 1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }

    void paintPlaceholder(const ReplacedInfo& info, const Style& style, const D2D1_RECT_F& area, float radius) {
        const float width = area.right - area.left, height = area.bottom - area.top;
        const Argb ink = style.color & 0x00FFFFFFu;
        const float corner = radius > .5f ? radius : std::min(4.f * scale_, std::min(width, height) * .5f);
        const float line = std::max(1.f, std::round(scale_)), half = line * .5f;
        target_->FillRoundedRectangle(D2D1::RoundedRect(area, corner, corner), brush(withAlpha(ink, 0x14)));
        if (width > 2 * line && height > 2 * line)
            target_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(area.left + half, area.top + half, area.right - half, area.bottom - half),
                                                            std::max(0.f, corner - half), std::max(0.f, corner - half)), brush(withAlpha(ink, 0x40)), line);
        const Argb strong = withAlpha(ink, 0xB4);
        const float labelSize = 12.f * scale_, gap = 6.f * scale_, pad = 8.f * scale_;
        if (height >= 56.f * scale_ && width >= 96.f * scale_) {
            const float glyph = std::clamp(height * .22f, 18.f * scale_, 32.f * scale_);
            const float group = glyph + gap + labelSize * 1.3f;
            const float top = area.top + (height - group) * .5f;
            paintGlyph(info.glyph, area.left + (width - glyph) * .5f, top, glyph, strong);
            drawLabel(info.label, style, labelSize, strong, area.left + pad, top + glyph + gap + labelSize * .65f, width - 2 * pad, true);
            return;
        }
        const float glyph = std::min(16.f * scale_, height - 6.f * scale_);
        if (glyph < 6.f * scale_ || width < glyph + 2 * pad) return;
        const float centre = (area.top + area.bottom) * .5f;
        paintGlyph(info.glyph, area.left + pad, centre - glyph * .5f, glyph, strong);
        const float start = area.left + pad + glyph + gap;
        drawLabel(info.label, style, labelSize, strong, start, centre, area.right - pad - start, false);
    }

    // ------------------------------------------------------------------------------------------ code
    void paintCode(const Box& box, const Style& style, const D2D1_RECT_F& edge, float x, float y) {
        const CodeInfo& code = *box.code;
        const size_t lines = code.starts.size();
        const float lineHeight = code.lineHeight, left = x + box.contentLeft(), topY = y + box.contentTop();
        if (lines == 0 || lineHeight <= 0) return;
        const float firstLine = std::floor((top_ - topY) / lineHeight), lastLine = std::ceil((bottom_ - topY) / lineHeight);
        if (lastLine <= 0) return;
        const size_t first = firstLine <= 0 ? 0 : static_cast<size_t>(firstLine);
        const size_t last = std::min(lines, static_cast<size_t>(lastLine));
        if (first >= last) return;

        Scope scope(target_);
        scope.clip(D2D1::RectF(edge.left + box.border[3], edge.top + box.border[0], edge.right - box.border[1], edge.bottom - box.border[2]));
        const Argb backdrop = alphaOf(style.background) >= 0x80 ? style.background : page_.canvas;
        const Palette& palette = luminance(backdrop) < .5f ? kDarkCode : kLightCode;
        const bool highlight = !code.extension.empty() && syntax::highlighted(code.extension);
        const std::wstring_view all = code.text;
        const auto lineView = [&](size_t index) -> std::wstring_view {
            if (index >= lines) return {};
            const size_t begin = code.starts[index], end = index + 1 < lines ? code.starts[index + 1] - 1 : all.size();
            return all.substr(begin, end - begin);
        };
        if (highlight) {
            auto& points = code.checkpoints;
            if (points.empty()) points.emplace_back(syntax::grammarFor(code.extension));
            const size_t lastBlock = (last - 1) / kBlockLines;
            while (points.size() <= lastBlock) {
                syntax::Lexer lexer = points.back();
                const size_t block = points.size() - 1;
                for (size_t i = block * kBlockLines; i < (block + 1) * kBlockLines && i < lines; ++i) lexer.skim(lineView(i), lineView(i + 1));
                points.push_back(std::move(lexer));
            }
        }

        std::vector<syntax::Span> spans;
        for (size_t block = first / kBlockLines; block * kBlockLines < last; ++block) {
            const size_t blockStart = block * kBlockLines;
            const size_t from = std::max(first, blockStart), to = std::min(last, blockStart + kBlockLines);
            const size_t begin = code.starts[from];
            const auto tail = lineView(to - 1);
            const size_t end = static_cast<size_t>(tail.data() - all.data()) + tail.size();
            text::Ifc ifc;
            ifc.text.assign(all.substr(begin, end - begin));
            ifc.family = code.family;
            ifc.size = code.size;
            ifc.weight = code.weight;
            ifc.italic = code.italic;
            ifc.lineHeight = lineHeight;
            ifc.uniform = true;
            ifc.wrap = false;
            ifc.align = TextAlign::left;
            const auto add = [&](size_t start, size_t length, Argb color) {
                if (length == 0) return;
                if (!ifc.runs.empty() && ifc.runs.back().color == color && ifc.runs.back().start + ifc.runs.back().length == start) {
                    ifc.runs.back().length += static_cast<uint32_t>(length);
                    return;
                }
                ifc.runs.push_back({static_cast<uint32_t>(start), static_cast<uint32_t>(length), code.family, code.size, code.weight, code.italic,
                                    false, false, 0.f, color});
            };
            std::optional<syntax::Lexer> lexer;
            if (highlight) lexer = code.checkpoints[block];
            for (size_t i = highlight ? blockStart : from; i < to; ++i) {
                const std::wstring_view content = lineView(i);
                if (lexer) {
                    spans.clear();
                    lexer->line(content, lineView(i + 1), spans);
                }
                if (i < from) continue;
                const size_t offset = code.starts[i] - begin;
                if (code.diff && !content.empty()) {
                    const bool added = content.front() == L'+' && !content.starts_with(L"+++"), removed = content.front() == L'-' && !content.starts_with(L"---");
                    if (added || removed)
                        fillRect(D2D1::RectF(x + box.border[3], topY + static_cast<float>(i) * lineHeight, x + box.width - box.border[1],
                                             topY + static_cast<float>(i + 1) * lineHeight), added ? palette.addedTint : palette.removedTint);
                }
                size_t cursor = 0;
                for (const auto& span : spans) {
                    if (span.start < cursor || span.start >= content.size()) continue;
                    const size_t length = std::min<size_t>(span.length, content.size() - span.start);
                    add(offset + cursor, span.start - cursor, code.color);
                    add(offset + span.start, length, codeColor(span.kind, code.color, palette));
                    cursor = span.start + length;
                }
                add(offset + cursor, content.size() - cursor, code.color);
            }
            if (ifc.runs.empty() && !ifc.text.empty()) add(0, ifc.text.size(), code.color);
            const text::Shaped shaped = text::shape(ifc, kFar);
            if (shaped.layout) (void)text::draw(brushes_, ifc, shaped.layout.get(), left, topY + static_cast<float>(from) * lineHeight);
        }
    }

    const Page& page_;
    ID2D1RenderTarget* target_;
    text::Brushes brushes_;
    std::vector<PreviewLink>* links_;
    wil::com_ptr<ID2D1Factory> factory_;
    wil::com_ptr<ID2D1StrokeStyle> strokes_[4];
    wil::com_ptr<ID2D1StrokeStyle> rounded_;
    std::map<std::tuple<const Image*, UINT, UINT>, wil::com_ptr<ID2D1Bitmap>> bitmaps_;
    float top_, bottom_, scale_;
};
}  // namespace

void paintPage(const Page& page, ID2D1RenderTarget* target, float scrollY, float viewWidth, float viewHeight,
               std::vector<PreviewLink>* links) {
    if (!page.root || !target) return;
    const size_t before = links ? links->size() : 0;
    try {
        target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        D2D1_MATRIX_3X2_F previous{};
        target->GetTransform(&previous);
        target->SetTransform(D2D1::Matrix3x2F::Translation(0.f, -scrollY) * previous);
        {
            Scope scope(target);
            scope.clip(D2D1::RectF(0.f, scrollY, viewWidth, scrollY + viewHeight));
            Painter painter(page, target, scrollY, scrollY + viewHeight, links);
            painter.paint(*page.root, page.root->x, page.root->y);
        }
        target->SetTransform(previous);
    } catch (...) {
        target->SetTransform(D2D1::IdentityMatrix());
    }
    if (!links) return;
    // Only what shows inside the bitmap can be clicked.
    const RECT view{0, 0, static_cast<LONG>(std::ceil(viewWidth)), static_cast<LONG>(std::ceil(viewHeight))};
    const auto outside = std::remove_if(links->begin() + static_cast<std::ptrdiff_t>(before), links->end(),
                                        [&](PreviewLink& link) { return !IntersectRect(&link.area, &link.area, &view); });
    links->erase(outside, links->end());
}
}
