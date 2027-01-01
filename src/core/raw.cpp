#include "graphics.h"
#include "groups.h"
#include "raw_layout.h"
#include "raw_meta.h"
#include "tools.h"

namespace eve {
namespace {
using namespace raw;

// Per-document state: the file is analysed once, and a WIC failure is remembered.
struct State {
    Layout layout;
    bool wicUnusable = false;
};

// Tests (and machines without the codec) can skip WIC to exercise the embedded-JPEG route.
bool wicDisabled() {
    wchar_t value[4]{};
    return GetEnvironmentVariableW(L"EVE_RAW_NO_WIC", value, 4) == 1 && value[0] == L'1';
}

std::shared_ptr<State> stateOf(const Document& doc) {
    if (doc.cache) return std::static_pointer_cast<State>(doc.cache);
    Source src(doc);
    auto state = std::make_shared<State>();
    state->layout = analyze(src, doc.data);
    doc.cache = state;
    return state;
}

int orientationOf(const Layout& layout, const Candidate* preview) {
    return layout.meta.orientation ? layout.meta.orientation : preview ? preview->orientation : 0;
}

Result<wil::com_ptr<IWICBitmapSource>> wicSource(const Document& doc) {
    auto wic = imaging();
    wil::com_ptr<IWICBitmapDecoder> decoder;
    wil::com_ptr<IWICBitmapSource> thumb;
    wil::com_ptr<IWICBitmapFrameDecode> frame;
    auto stream = doc.stream->rewind();
    GUID format{};
    if (FAILED(wic->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.put())) ||
        FAILED(decoder->GetContainerFormat(&format)) || format == GUID_ContainerFormatTiff)
        return fail("No WIC codec is installed for this format");
    if (SUCCEEDED(decoder->GetThumbnail(thumb.put()))) return thumb;
    if (SUCCEEDED(decoder->GetFrame(0, frame.put()))) {
        if (SUCCEEDED(frame->GetThumbnail(thumb.put()))) return thumb;
        UINT w{}, h{};
        if (SUCCEEDED(frame->GetSize(&w, &h)) && validImage(w, h)) return frame.query<IWICBitmapSource>();
    }
    return fail("Unsupported or corrupt embedded image");
}

Result<Bitmap> decode(Source& src, Candidate& c, UINT side) try {
    if (c.rowBytes) {
        const size_t size = size_t(c.rowBytes) * c.height;
        auto rows = src.read(c.offset, size);
        if (!rows || rows->size() < size) return fail("Unsupported or corrupt embedded image");
        std::vector<BYTE> pixels(size_t(c.width) * c.height * 4);
        for (size_t y = 0; y < c.height; ++y)
            for (size_t x = 0; x < c.width; ++x) {
                const auto* in = reinterpret_cast<const BYTE*>(rows->data()) + y * c.rowBytes + x * 3;
                BYTE* out = pixels.data() + (y * c.width + x) * 4;
                out[0] = in[0];
                out[1] = in[1];
                out[2] = in[2];
                out[3] = 255;
            }
        return rgba(pixels, c.width, c.height, side);
    }
    auto jpeg = readJpeg(src, c);
    if (!jpeg) return std::unexpected(jpeg.error());
    auto frame = decodeImage(*jpeg);
    if (!frame) return std::unexpected(frame.error());
    return scale(frame->get(), side);
} catch (const wil::ResultException& e) {
    return fail("Unsupported or corrupt embedded image", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory while decoding", E_OUTOFMEMORY);
}

// Best embedded preview for `side`; the next candidates are tried when one does not decode.
Result<Bitmap> fromLayout(const Document& doc, State& state, UINT side) {
    Source src(doc);
    auto last = fail("No embedded EXIF JPEG");
    int attempts = 0;
    for (const auto index : tryOrder(state.layout, side)) {
        if (attempts++ == 3) break;
        auto& candidate = state.layout.candidates[index];
        auto bitmap = decode(src, candidate, side);
        if (bitmap) return orient(std::move(*bitmap), orientationOf(state.layout, &candidate));
        last = std::unexpected(bitmap.error());
    }
    return std::unexpected(last.error());
}

Result<Bitmap> render(const Document& doc, UINT side) {
    const auto state = stateOf(doc);
    const auto& layout = state->layout;
    if (!wicDisabled() && !state->wicUnusable) {
        auto source = wicSource(doc);
        if (!source) {
            state->wicUnusable = true;
        } else {
            UINT w{}, h{};
            THROW_IF_FAILED((*source)->GetSize(&w, &h));
            const UINT longest = std::max(w, h);
            const bool larger = std::ranges::any_of(layout.candidates, [&](const Candidate& c) { return c.longest() > longest; });
            if (longest < side && larger)
                if (auto embedded = fromLayout(doc, *state, side)) return embedded;
            const auto* best = layout.candidates.empty() ? nullptr : &layout.candidates.front();
            return orient(scale(source->get(), side), orientationOf(layout, best));
        }
    }
    return fromLayout(doc, *state, side);
}

class RawExifHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "RawExifHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override {
        static const auto list = [] {
            std::vector<std::string_view> all{".cr2",".cr3",".nef",".arw",".dng",".raf",".rw2",".orf",".pef",".srw"};
#if ENABLE_EXTRA_CODECS
            all.insert(all.end(), std::begin(groups::rawExtra), std::end(groups::rawExtra));
#endif
            return all;
        }();
        return list;
    }
    bool probe(std::string_view, Bytes b) const override { return b.size() >= 12 && detect(b) != Format::none; }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override try {
        return render(doc, side);
    } catch (const wil::ResultException& e) {
        return fail("Unsupported or corrupt embedded image", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Out of memory while decoding", E_OUTOFMEMORY);
    } catch (...) {
        return fail("Unsupported or corrupt embedded image", E_FAIL);
    }
    Result<Properties> read_properties(const Document& doc) const override try {
        const auto state = stateOf(doc);
        const auto& layout = state->layout;
        const auto* best = layout.candidates.empty() ? nullptr : &layout.candidates.front();
        const int orientation = orientationOf(layout, best);
        UINT previewW = 0, previewH = 0;
        if (best) {
            std::tie(previewW, previewH) = orientedSize(best->width, best->height, orientation);
        } else if (!wicDisabled() && !state->wicUnusable) {
            if (auto source = wicSource(doc)) THROW_IF_FAILED((*source)->GetSize(&previewW, &previewH));
            else state->wicUnusable = true;
        }
        if (!best && !previewW && !layout.meta.any()) return fail("No embedded EXIF JPEG");
        Properties p;
        const bool sized = layout.meta.width && layout.meta.height;
        std::tie(p.width, p.height) = sized ? orientedSize(layout.meta.width, layout.meta.height, orientation)
                                            : std::pair{previewW, previewH};
        p.comment = std::wstring(doc.language.text(L"RAW preview"));
        if (previewW) p.comment += std::format(L" | {} x {}", previewW, previewH);
        if (const auto name = camera(layout.meta); !name.empty()) p.comment += L" | " + name;
        p.details = describe(layout.meta, p.width, p.height, orientation, doc.language);
        if (!previewW)
            p.details.emplace_back(std::wstring(doc.language.text(L"Note")), std::wstring(doc.language.text(L"No embedded preview")));
        return p;
    } catch (const wil::ResultException& e) {
        return fail("Unsupported or corrupt embedded image", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Out of memory while decoding", E_OUTOFMEMORY);
    } catch (...) {
        return fail("Unsupported or corrupt embedded image", E_FAIL);
    }
};
}
const IFormatHandler& rawExif() { static RawExifHandler h; return h; }
}
