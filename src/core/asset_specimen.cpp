#include "asset_specimen.h"
#include "typesetter.h"
#include <dwrite_3.h>
#include <atomic>
#include <map>

namespace eve::asset {
namespace {
// Every text line gets a box of `lineRatio` ems whose baseline sits one em below its top, whatever the font's own
// ascent and descent are. That keeps the specimen rhythm stable for fonts with odd vertical metrics.
constexpr float lineRatio = 1.3f;
constexpr std::wstring_view upper = L"ABCDEFGHIJKLMNOPQRSTUVWXYZ", lower = L"abcdefghijklmnopqrstuvwxyz",
                            figures = L"0123456789 !?&@#$%*()[]{}<>/+=-_", pangram = L"The quick brown fox jumps over the lazy dog";

// Keeps the font image alive for as long as DirectWrite references the in-memory file.
class ImageOwner final : public IUnknown {
    std::atomic<ULONG> references_{1};
    std::shared_ptr<const Buffer> image_;
    ~ImageOwner() = default;
public:
    explicit ImageOwner(std::shared_ptr<const Buffer> image) : image_(std::move(image)) {}
    STDMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != __uuidof(IUnknown)) return E_NOINTERFACE;
        *out = static_cast<IUnknown*>(this);
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++references_; }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG remaining = --references_;
        if (!remaining) delete this;
        return remaining;
    }
};

std::wstring textOf(IDWriteLocalizedStrings* strings) {
    UINT32 index = 0, length = 0;
    BOOL exists = FALSE;
    if (FAILED(strings->FindLocaleName(L"en-us", &index, &exists)) || !exists) index = 0;
    THROW_IF_FAILED(strings->GetStringLength(index, &length));
    std::wstring text(size_t(length) + 1, L'\0');
    THROW_IF_FAILED(strings->GetString(index, text.data(), length + 1));
    text.resize(length);
    return text;
}
void append(std::wstring& text, char32_t c) {
    if (c < 0x10000) {
        text += static_cast<wchar_t>(c);
    } else {
        c -= 0x10000;
        text += static_cast<wchar_t>(0xd800 + (c >> 10));
        text += static_cast<wchar_t>(0xdc00 + (c & 0x3ff));
    }
}
std::vector<UINT32> codePoints(std::wstring_view text) {
    std::vector<UINT32> out;
    for (size_t i = 0; i < text.size(); ++i) {
        UINT32 c = text[i];
        if (c >= 0xd800 && c <= 0xdbff && i + 1 < text.size() && text[i + 1] >= 0xdc00 && text[i + 1] <= 0xdfff)
            c = 0x10000 + ((c - 0xd800) << 10) + (text[++i] - 0xdc00u);
        out.push_back(c);
    }
    return out;
}
// Characters worth showing in a glyph grid: no controls, spaces, format characters or bare combining marks.
bool displayable(char32_t c) noexcept {
    if (c < 0x21 || (c >= 0x7f && c <= 0xa0) || c == 0xad || (c >= 0xd800 && c <= 0xdfff)) return false;
    if ((c >= 0x300 && c <= 0x36f) || (c >= 0x2000 && c <= 0x200f) || (c >= 0x2028 && c <= 0x202f) ||
        (c >= 0x205f && c <= 0x206f) || c == 0x3000 || (c >= 0xfe00 && c <= 0xfe0f) || c == 0xfeff ||
        (c >= 0xfdd0 && c <= 0xfdef) || (c >= 0xfff0 && c <= 0xffff) || (c & 0xfffe) == 0xfffe ||
        (c >= 0xe0000 && c <= 0xe0fff))
        return false;
    return true;
}

// The font image registered with a private DirectWrite factory: nothing is installed on the system, and the
// system font collection is never touched.
class DirectWrite {
    wil::com_ptr<IDWriteFactory5> factory_;
    wil::com_ptr<IDWriteInMemoryFontFileLoader> loader_;
    wil::com_ptr<IDWriteFontCollection1> collection_;
    wil::com_ptr<IDWriteFontFace> face_;
    std::map<int, wil::com_ptr<IDWriteTextFormat>> formats_;
    DWRITE_FONT_WEIGHT weight_ = DWRITE_FONT_WEIGHT_NORMAL;
    DWRITE_FONT_STYLE style_ = DWRITE_FONT_STYLE_NORMAL;
    DWRITE_FONT_STRETCH stretch_ = DWRITE_FONT_STRETCH_NORMAL;
    DWRITE_FONT_METRICS metrics_{};
    bool registered_ = false;
public:
    std::wstring family;
    DirectWrite() = default;
    DirectWrite(const DirectWrite&) = delete;
    DirectWrite& operator=(const DirectWrite&) = delete;
    ~DirectWrite() {
        formats_.clear();
        if (registered_) factory_->UnregisterFontFileLoader(loader_.get());
    }

    void load(const WebFont& font) {
        THROW_HR_IF(E_INVALIDARG, !font.sfnt || font.sfnt->empty() || font.sfnt->size() > fontLimit);
        THROW_IF_FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory5),
                                            reinterpret_cast<IUnknown**>(factory_.put())));
        THROW_IF_FAILED(factory_->CreateInMemoryFontFileLoader(loader_.put()));
        THROW_IF_FAILED(factory_->RegisterFontFileLoader(loader_.get()));
        registered_ = true;
        wil::com_ptr<IUnknown> owner;
        owner.attach(new (std::nothrow) ImageOwner(font.sfnt));
        THROW_IF_NULL_ALLOC(owner);
        wil::com_ptr<IDWriteFontFile> file;
        THROW_IF_FAILED(loader_->CreateInMemoryFontFileReference(factory_.get(), font.sfnt->data(),
                                                                 static_cast<UINT32>(font.sfnt->size()), owner.get(), file.put()));
        wil::com_ptr<IDWriteFontSetBuilder1> builder;
        THROW_IF_FAILED(factory_->CreateFontSetBuilder(builder.put()));
        THROW_IF_FAILED(builder->AddFontFile(file.get()));
        wil::com_ptr<IDWriteFontSet> set;
        THROW_IF_FAILED(builder->CreateFontSet(set.put()));
        THROW_IF_FAILED(factory_->CreateFontCollectionFromFontSet(set.get(), collection_.put()));
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, collection_->GetFontFamilyCount() == 0);
        wil::com_ptr<IDWriteFontFamily1> owner_family;
        THROW_IF_FAILED(collection_->GetFontFamily(0, owner_family.put()));
        wil::com_ptr<IDWriteLocalizedStrings> names;
        THROW_IF_FAILED(owner_family->GetFamilyNames(names.put()));
        family = textOf(names.get());
        wil::com_ptr<IDWriteFont> match;
        THROW_IF_FAILED(owner_family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                           DWRITE_FONT_STYLE_NORMAL, match.put()));
        weight_ = match->GetWeight();
        style_ = match->GetStyle();
        stretch_ = match->GetStretch();
        THROW_IF_FAILED(match->CreateFontFace(face_.put()));
        face_->GetMetrics(&metrics_);
    }

    // Glyph ids of `text`, 0 where the font has no glyph.
    std::vector<UINT16> glyphs(std::span<const UINT32> points) const {
        std::vector<UINT16> ids(points.size());
        if (!points.empty())
            THROW_IF_FAILED(face_->GetGlyphIndices(points.data(), static_cast<UINT32>(points.size()), ids.data()));
        return ids;
    }
    bool covers(char32_t c) const {
        const UINT32 point = c;
        return glyphs({&point, 1})[0] != 0;
    }
    // `text` reduced to the characters the font can draw, so DirectWrite never falls back to a system font.
    std::wstring supported(std::wstring_view text) const {
        const auto points = codePoints(text);
        const auto ids = glyphs(points);
        std::wstring out;
        for (size_t i = 0; i < points.size(); ++i)
            if (ids[i] || points[i] == L' ') append(out, points[i]);
        return out;
    }
    // Mapped printable characters in ascending order (BMP first, then the next plane), at most `limit` of them.
    std::vector<char32_t> mapped(size_t limit, UINT32 from = 0x21) const {
        std::vector<char32_t> out;
        constexpr UINT32 chunk = 1024;
        std::array<UINT32, chunk> points;
        for (UINT32 base = from; base < 0x20000 && out.size() < limit; base += chunk) {
            for (UINT32 i = 0; i < chunk; ++i) points[i] = base + i;
            const auto ids = glyphs(points);
            for (UINT32 i = 0; i < chunk && out.size() < limit; ++i)
                if (ids[i] && displayable(points[i])) out.push_back(points[i]);
        }
        return out;
    }

    bool colour() const {
        wil::com_ptr<IDWriteFontFace2> face;
        return face_.try_query_to(&face) && face->IsColorFont();
    }
    float capHeight(float size) const noexcept {
        const float ratio = metrics_.designUnitsPerEm && metrics_.capHeight
            ? static_cast<float>(metrics_.capHeight) / static_cast<float>(metrics_.designUnitsPerEm) : .7f;
        return size * std::clamp(ratio, .3f, 1.f);
    }
    wil::com_ptr<IDWriteTextLayout> layout(std::wstring_view text, float size) {
        text = text.substr(0, 320);
        const int key = static_cast<int>(std::lround(size * 4));
        auto& format = formats_[key];
        if (!format) {
            THROW_IF_FAILED(factory_->CreateTextFormat(family.c_str(), collection_.get(), weight_, style_, stretch_,
                                                       size, L"en-us", format.put()));
            THROW_IF_FAILED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
            THROW_IF_FAILED(format->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, size * lineRatio, size));
        }
        wil::com_ptr<IDWriteTextLayout> layout;
        THROW_IF_FAILED(factory_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format.get(),
                                                   100000.f, size * lineRatio, layout.put()));
        return layout;
    }
};

class Sheet {
    const WebFont& font_;
    const Document& doc_;
    DirectWrite dw_;
    Canvas canvas_;
    const bool light_;
    const float edge_, size_, step_;
    Typesetter ui_;
public:
    Sheet(const WebFont& font, const Document& doc, UINT side, float uiSize)
        : font_(font), doc_(doc), canvas_(side), light_(lightTheme()), edge_(static_cast<float>(side)), size_(uiSize),
          step_(uiSize * 1.42f), ui_(canvas_, uiSize, light_, doc.language) {
        dw_.load(font);
    }

    UINT background() const noexcept { return light_ ? 0xf7f9fc : 0x151d29; }
    UINT band() const noexcept { return light_ ? 0xdceaff : 0x273956; }
    UINT rule() const noexcept { return light_ ? 0xc5d2e1 : 0x3b4d62; }
    UINT panel() const noexcept { return light_ ? 0xeaeff6 : 0x1d2736; }

    float measure(std::wstring_view text, float size) {
        DWRITE_TEXT_METRICS metrics{};
        THROW_IF_FAILED(dw_.layout(text, size)->GetMetrics(&metrics));
        return metrics.widthIncludingTrailingWhitespace;
    }
    // Draws one line of specimen text whose box starts at `top`; nothing is painted beyond `right`.
    void print(std::wstring_view text, float x, float top, float size, float right,
               Typesetter::Ink ink = Typesetter::plain) {
        if (text.empty() || right <= x) return;
        auto layout = dw_.layout(text, size);
        canvas_.target->PushAxisAlignedClip(D2D1::RectF(x, top - size, right, top + size * 2.f),
                                            D2D1_ANTIALIAS_MODE_ALIASED);
        canvas_.target->DrawTextLayout({x, top}, layout.get(), ui_.inks[ink].get(), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
        canvas_.target->PopAxisAlignedClip();
    }
    std::wstring heroText() {
        auto text = dw_.supported(L"Aa");
        if (!text.empty()) return text;
        for (const char32_t c : dw_.mapped(2)) append(text, c);
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, text.empty());
        return text;
    }

    Bitmap thumbnail() {
        canvas_.fill({0, 0, edge_, edge_}, background());
        const auto hero = heroText();
        const bool labelled = edge_ >= 96;
        const float room = edge_ * .84f;
        float size = edge_ * .46f;
        if (const float width = measure(hero, size); width > room) size *= room / width;
        const float width = measure(hero, size), centre = labelled ? edge_ * .38f : edge_ * .5f;
        print(hero, (edge_ - width) / 2, centre + dw_.capHeight(size) / 2 - size, size, edge_);
        if (labelled) {
            const float margin = edge_ * .05f;
            ui_.draw(dw_.family, margin, edge_ - margin - step_, edge_ * .58f - margin, step_, Typesetter::faint, {}, false,
                     true);
        }
        auto bitmap = canvas_.finish();
        stampBadge(bitmap, doc_);
        return bitmap;
    }

    Bitmap preview();
};

Bitmap Sheet::preview() {
    const auto& names = font_.info.names;
    const auto language = doc_.language;
    const float margin = std::max(size_ * .8f, edge_ * .03f), contentRight = edge_ - margin;
    const float contentWidth = contentRight - margin, bottom = edge_ - margin, gap = size_ * .5f;
    canvas_.fill({0, 0, edge_, edge_}, background());

    const float head = step_ * 1.6f, chipTop = (head - step_) / 2;
    const auto label = iconLabel(doc_.extension);
    canvas_.fill({0, 0, edge_, head}, band());
    const float chip = size_ * (.66f * static_cast<float>(label.size()) + 1.3f);
    canvas_.fill({margin, chipTop, margin + chip, chipTop + step_}, iconColor(doc_.handler->name(), doc_.extension));
    ui_.draw(label, margin + size_ * .65f, chipTop, chip, step_, Typesetter::badge);
    const float titleX = margin * 2 + chip;
    std::wstring title = names.family;
    if (!names.style.empty()) title += (title.empty() ? L"" : L" ") + names.style;
    std::wstring detail = std::format(L"{} {}", font_.info.glyphs, language.text(font_.info.glyphs == 1 ? L"glyph" : L"glyphs"));
    detail += font_.info.cff ? L" | CFF" : L" | TrueType";
    const float detailWidth = std::min(contentWidth * .42f, size_ * .62f * static_cast<float>(detail.size()));
    ui_.draw(title.empty() ? dw_.family : title, titleX, chipTop, contentRight - titleX - detailWidth - gap, step_,
             Typesetter::heading, {}, false, true);
    ui_.draw(detail, contentRight - detailWidth, chipTop, detailWidth, step_, Typesetter::faint, {}, true, true);

    float y = head + margin * .8f;
    // Hero: the big "Aa" next to the facts stored in the font.
    const auto hero = heroText();
    float heroSize = edge_ * .19f;
    if (const float width = measure(hero, heroSize); width > contentWidth * .5f) heroSize *= contentWidth * .5f / width;
    const float heroWidth = measure(hero, heroSize), heroBox = heroSize * lineRatio;
    print(hero, margin, y, heroSize, contentRight);
    std::vector<std::pair<std::wstring, std::wstring>> facts;
    const auto fact = [&](std::wstring_view key, std::wstring value) {
        if (!value.empty()) facts.emplace_back(std::wstring(language.text(key)), std::move(value));
    };
    fact(L"Version", names.version);
    fact(L"Designer", names.designer.empty() ? font_.meta.credits : names.designer);
    fact(L"Manufacturer", names.manufacturer.empty() ? font_.meta.vendor : names.manufacturer);
    fact(L"License", names.license.empty() ? font_.meta.license : names.license);
    fact(L"Copyright", names.copyright.empty() ? font_.meta.copyright : names.copyright);
    const float factsX = margin + heroWidth + margin * 1.5f;
    const auto fit = static_cast<size_t>(std::max(0.f, std::floor(heroBox / step_)));
    const size_t factRows = std::min(facts.size(), fit);
    if (contentRight - factsX > size_ * 12) {
        float labelWidth = 0;
        for (size_t i = 0; i < factRows; ++i)
            labelWidth = std::max(labelWidth, static_cast<float>(facts[i].first.size()) * size_ * .62f);
        labelWidth += size_;
        float fy = y + heroSize * .65f - static_cast<float>(factRows) * step_ / 2;
        for (size_t i = 0; i < factRows; ++i, fy += step_) {
            ui_.draw(facts[i].first, factsX, fy, labelWidth, step_, Typesetter::faint, {}, false, true);
            ui_.draw(facts[i].second, factsX + labelWidth, fy, contentRight - factsX - labelWidth, step_,
                     Typesetter::plain, {}, false, true);
        }
    }
    y += heroBox + gap;
    canvas_.fill({margin, y, contentRight, y + 1}, rule());
    y += gap * 1.5f;

    const auto mapped = dw_.mapped(640);
    const float cellTarget = edge_ * .055f, gridMinimum = cellTarget * 2 + step_;
    const bool hasGrid = !mapped.empty() && bottom - y > gridMinimum * 1.5f;
    const float reserve = hasGrid ? gridMinimum : 0;
    const auto usable = [](std::wstring_view shown, std::wstring_view wanted) {
        return shown.size() >= 4 && shown.size() * 5 >= wanted.size() * 3;
    };

    const float lineSize = edge_ * .052f;
    bool drewLetters = false;
    for (const auto wanted : {upper, lower, figures}) {
        const auto shown = dw_.supported(wanted);
        if (!usable(shown, wanted) || y + lineSize * lineRatio + reserve > bottom) continue;
        float size = lineSize;
        if (const float width = measure(shown, size); width > contentWidth) size *= contentWidth / width;
        print(shown, margin, y + lineSize - size, size, contentRight);
        y += lineSize * lineRatio + gap * .6f;
        drewLetters = true;
    }
    if (drewLetters) y += gap * .6f;

    const auto sentence = dw_.supported(pangram);
    if (usable(sentence, pangram)) {
        const float labelWidth = size_ * 3.6f;
        for (const float size : {12.f, 18.f, 24.f, 36.f, 48.f}) {
            const float box = size * lineRatio;
            if (y + box + reserve > bottom) break;
            ui_.draw(std::format(L"{} px", static_cast<int>(size)), margin, y + size - size_ * .83f, labelWidth, step_,
                     Typesetter::faint);
            print(sentence, margin + labelWidth, y, size, contentRight);
            y += box + gap * .5f;
        }
        y += gap;
    }

    if (hasGrid && bottom - y >= cellTarget * 2) {
        const float target = drewLetters ? cellTarget : cellTarget * 1.6f;
        const auto columns = std::max<size_t>(6, static_cast<size_t>(contentWidth / target));
        const float cell = contentWidth / static_cast<float>(columns);
        const auto rows = static_cast<size_t>((bottom - y) / cell);
        // Beyond-ASCII characters first: the lines above already show the basic Latin letters.
        std::vector<char32_t> pool;
        // Colour fonts are mostly emoji: show those rather than the Latin supplement.
        if (dw_.colour()) pool = dw_.mapped(columns * rows, 0x1f000);
        if (pool.size() < columns) {
            pool.clear();
            for (const auto c : mapped) if (c > 0xa0) pool.push_back(c);
        }
        if (pool.size() < columns) pool.assign(mapped.begin(), mapped.end());
        const float glyph = cell * .56f;
        for (size_t i = 0; i < pool.size() && i < columns * rows; ++i) {
            const float x = margin + static_cast<float>(i % columns) * cell, top = y + static_cast<float>(i / columns) * cell;
            canvas_.fill({x + 1, top + 1, x + cell - 1, top + cell - 1}, panel());
            std::wstring text;
            append(text, pool[i]);
            float size = glyph;
            if (const float width = measure(text, size); width > cell * .86f) size *= cell * .86f / width;
            const float width = measure(text, size);
            print(text, x + (cell - width) / 2, top + cell / 2 + dw_.capHeight(size) / 2 - size, size, x + cell - 1);
        }
    }
    return canvas_.finish();
}

template<class Draw>
Result<Bitmap> guarded(const char* what, Draw&& draw) try {
    return draw();
} catch (const wil::ResultException& e) {
    return fail(what, e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory while drawing", E_OUTOFMEMORY);
}
}

Result<Bitmap> specimenThumbnail(const WebFont& font, const Document& doc, UINT side) {
    return guarded("Cannot draw the font specimen", [&] {
        Sheet sheet(font, doc, side, std::max(5.f, static_cast<float>(side) / 15));
        return sheet.thumbnail();
    });
}

Result<Bitmap> specimenPreview(const WebFont& font, const Document& doc, UINT side) {
    return guarded("Cannot draw the font specimen", [&] {
        Sheet sheet(font, doc, side, std::clamp(static_cast<float>(side) / 38, 10.f, 19.f));
        return sheet.preview();
    });
}

Result<FaceProbe> probeFace(const WebFont& font, size_t limit) try {
    DirectWrite dw;
    dw.load(font);
    FaceProbe probe;
    probe.family = dw.family;
    probe.mapped = dw.mapped(limit);
    probe.latin = dw.covers(U'A') && dw.covers(U'a');
    return probe;
} catch (const wil::ResultException& e) {
    return fail("Cannot load the font in DirectWrite", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory while loading the font", E_OUTOFMEMORY);
}
}
