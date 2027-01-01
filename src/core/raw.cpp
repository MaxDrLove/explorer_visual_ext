#include "graphics.h"

namespace eve {
namespace {
struct Region { uint64_t offset; size_t size; };
Result<Region> embedded(const Document& doc) {
    const Bytes b = doc.data;
    if (doc.extension == ".raf" && b.size() >= 92)
        return Region{number(b, 84, 4), number(b, 88, 4)};
    if (doc.extension == ".cr3") {
        // Canon THMB / PRVW boxes carry a length-prefixed JPEG, not a TIFF IFD.
        const auto s = chars(b);
        for (const auto tag : {"THMB"sv, "PRVW"sv}) {
            const auto at = s.find(tag);
            if (at == s.npos || at < 4) continue;
            const auto p = at + (tag == "THMB" ? 16 : 20);
            if (p <= b.size() && s.substr(p).starts_with("\xff\xd8"))
                return Region{p, number(b, p - 4, 4)};
        }
        return fail("No embedded CR3 thumbnail in prefix");
    }
    const bool le = chars(b).starts_with("II");
    auto get = [le](Bytes bytes, size_t offset, size_t n) { return number(bytes, offset, n, le); };
    std::array<uint32_t, 16> directories{get(b, 4, 4)};
    size_t pending = 1;
    for (size_t i = 0; i < pending; ++i) {
        const uint64_t at = directories[i];
        if (!at || at + 2 > doc.stream->size()) continue;
        Buffer storage;
        Bytes dir;
        if (at + 2 <= b.size()) dir = b.subspan(at);
        if (dir.empty() || dir.size() < 6ull + get(dir, 0, 2) * 12) {
            auto window = doc.stream->read(at, std::min<uint64_t>(65536, doc.stream->size() - at));
            if (!window) return std::unexpected(window.error());
            storage = std::move(*window);
            dir = storage;
        }
        const auto n = get(dir, 0, 2);
        if (n > 4096 || 6 + n * 12 > dir.size()) continue;
        uint32_t offset{}, size{}, strip{}, length{}, compression{};
        for (size_t j = 2; j < 2 + n * 12; j += 12) {
            const auto tag = get(dir, j, 2), type = get(dir, j + 2, 2), count = get(dir, j + 4, 4);
            const auto value = get(dir, j + 8, type == 3 && count == 1 ? 2 : 4);
            if (tag == 0x2e && count > 4 && doc.extension == ".rw2") return Region{value, count};
            if (tag == 330 && count > 1 && count <= 16 && value + 4ull * count <= b.size()) {
                for (size_t k = 0; k < count && pending < directories.size(); ++k)
                    directories[pending++] = get(b, value + 4 * k, 4);
            }
            if (count != 1 || (type != 3 && type != 4 && type != 13)) continue;
            switch (tag) {
            case 513: offset = value; break;
            case 514: size = value; break;
            case 259: compression = value; break;
            case 273: strip = value; break;
            case 279: length = value; break;
            case 330: case 34665:
                if (pending < directories.size()) directories[pending++] = value;
                break;
            }
        }
        if (offset && size) return Region{offset, size};
        if (strip && length && (compression == 6 || compression == 7) &&
            strip + 2ull <= b.size() && chars(b).substr(strip).starts_with("\xff\xd8"))
            return Region{strip, length};
        const auto next = get(dir, 2 + n * 12, 4);
        if (next && pending < directories.size()) directories[pending++] = next;
    }
    return fail("No embedded EXIF JPEG");
}
Result<wil::com_ptr<IWICBitmapSource>> source(const Document& doc) {
    auto wic = imaging();
    wil::com_ptr<IWICBitmapDecoder> decoder;
    wil::com_ptr<IWICBitmapSource> thumb;
    wil::com_ptr<IWICBitmapFrameDecode> frame;
    auto stream = doc.stream->rewind();
    GUID format{};
    if (SUCCEEDED(wic->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.put())) &&
        SUCCEEDED(decoder->GetContainerFormat(&format)) && format != GUID_ContainerFormatTiff) {
        if (SUCCEEDED(decoder->GetThumbnail(thumb.put()))) return thumb;
        if (SUCCEEDED(decoder->GetFrame(0, frame.put()))) {
            if (SUCCEEDED(frame->GetThumbnail(thumb.put()))) return thumb;
            UINT w{}, h{};
            if (SUCCEEDED(frame->GetSize(&w, &h)) && validImage(w, h)) return frame.query<IWICBitmapSource>();
        }
    }
    auto part = embedded(doc);
    if (!part) return std::unexpected(part.error());
    if (part->size < 4 || part->size > 8 * MiB) return fail("Invalid embedded JPEG size");
    Buffer storage;
    Bytes jpeg;
    if (part->offset + part->size <= doc.data.size())
        jpeg = Bytes(doc.data).subspan(part->offset, part->size);
    else {
        auto range = doc.stream->read(part->offset, part->size);
        if (!range) return std::unexpected(range.error());
        storage = std::move(*range);
        jpeg = storage;
    }
    if (!chars(jpeg).starts_with("\xff\xd8\xff")) return fail("Invalid JPEG reference");
    THROW_IF_FAILED(wic->CreateDecoder(GUID_ContainerFormatJpeg, nullptr, decoder.put()));
    THROW_IF_FAILED(decoder->Initialize(memoryStream(jpeg).get(), WICDecodeMetadataCacheOnDemand));
    THROW_IF_FAILED(decoder->GetFrame(0, frame.put()));
    return frame.query<IWICBitmapSource>();
}
class RawExifHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "RawExifHandler"; }
    std::span<const std::string_view> extensions() const noexcept override {
        static constexpr std::string_view list[]{".cr2",".cr3",".nef",".arw",".dng",".raf",".rw2",".orf",".pef",".srw"};
        return list;
    }
    bool probe(std::string_view ext, Bytes b) const override {
        const auto s = chars(b);
        if (b.size() < 12) return false;
        if (ext == ".raf") return s.starts_with("FUJIFILMCCD-RAW ");
        if (ext == ".cr3") return s.substr(4).starts_with("ftypcrx ");
        if (ext == ".rw2" && s.starts_with("IIU\0"sv)) return true;
        if (ext == ".orf" && (s.starts_with("IIRO") || s.starts_with("IIRS") || s.starts_with("MMOR"))) return true;
        return s.starts_with("II*\0"sv) || s.starts_with("MM\0*"sv);
    }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        auto src = source(doc);
        if (!src) return std::unexpected(src.error());
        return scale(src->get(), side);
    }
    Result<Properties> read_properties(const Document& doc) const override {
        auto src = source(doc);
        if (!src) return std::unexpected(src.error());
        UINT w{}, h{};
        THROW_IF_FAILED((*src)->GetSize(&w, &h));
        return Properties{.comment = std::format(L"{} | {} x {}", doc.language.text(L"RAW preview"), w, h),
                          .width = w, .height = h};
    }
};
}
const IFormatHandler& rawExif() { static RawExifHandler h; return h; }
}
