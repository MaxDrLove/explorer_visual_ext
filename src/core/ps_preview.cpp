#include "ps_preview.h"

#include "graphics.h"
#include "tools.h"
#include <numeric>

namespace eve::ps {
namespace {
constexpr uint64_t window = 4 * MiB;            // head and tail of the program that are searched for XMP and previews
constexpr size_t trailerBytes = 32 * 1024;      // where "(atend)" values are declared
constexpr uint32_t dosMagic = 0xC6D3D0C5;       // C5 D0 D3 C6, little endian
constexpr uint64_t dosHeaderSize = 30;
constexpr uint32_t placeableKey = 0x9AC6CDD7;
constexpr size_t placeableSize = 22;
constexpr size_t maxMetafile = 2 * MiB;
constexpr size_t maxMetafileRecords = 30000;
constexpr ULONGLONG metafileMilliseconds = 400;
constexpr size_t maxPreviews = 8;

struct Section {
    uint64_t offset{}, length{};
    explicit operator bool() const noexcept { return length != 0; }
};

// A section of the DOS EPS header (offset, length as little-endian words at `at`), or nothing when it lies outside
// the file or overlaps the header.
Section section(Bytes header, size_t at, uint64_t total) {
    const uint64_t offset = raw::rd32(header, at, true), length = raw::rd32(header, at + 4, true);
    if (!length || offset < dosHeaderSize || offset > total || length > total - offset) return {};
    return {offset, length};
}

// Pixel size of the first image of a TIFF preview without decoding it.
std::pair<UINT, UINT> tiffSize(raw::Source& src, uint64_t offset, uint64_t length) {
    const auto header = src.read(offset, 8);
    if (!header || header->size() < 8) return {};
    const Bytes h(*header);
    const bool little = chars(h).starts_with("II*\0"sv);
    if (!little && !chars(h).starts_with("MM\0*"sv)) return {};
    const uint64_t ifd = raw::rd32(h, 4, little);
    if (ifd < 8 || ifd + 2 > length) return {};
    const auto counted = src.read(offset + ifd, 2);
    if (!counted || counted->size() < 2) return {};
    const uint32_t count = std::min<uint32_t>(raw::rd16(*counted, 0, little), 64);
    if (!count || ifd + 2 + uint64_t(count) * 12 > length) return {};
    const auto entries = src.read(offset + ifd + 2, size_t(count) * 12);
    if (!entries || entries->size() < size_t(count) * 12) return {};
    uint32_t width = 0, height = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const size_t at = size_t(i) * 12;
        const auto tag = raw::rd16(*entries, at, little), type = raw::rd16(*entries, at + 2, little);
        const auto value = type == 3 ? raw::rd16(*entries, at + 8, little) : raw::rd32(*entries, at + 8, little);
        if (type != 3 && type != 4) continue;
        if (tag == 0x100) width = value;
        else if (tag == 0x101) height = value;
    }
    if (!raw::plausibleSize(width, height)) return {};
    return {width, height};
}

int16_t signedWord(Bytes b, size_t at) noexcept { return static_cast<int16_t>(raw::rd16(b, at, true)); }

// Size in pixels at 96 dpi of a placeable metafile header.
std::pair<UINT, UINT> metafileSize(Bytes header) {
    if (header.size() < placeableSize || raw::rd32(header, 0, true) != placeableKey) return {};
    const int width = std::abs(signedWord(header, 10) - signedWord(header, 6));
    const int height = std::abs(signedWord(header, 12) - signedWord(header, 8));
    const int inch = static_cast<int>(raw::rd16(header, 14, true));
    if (!width || !height || !inch) return {};
    return {static_cast<UINT>(std::clamp(width * 96 / inch, 1, 32768)),
            static_cast<UINT>(std::clamp(height * 96 / inch, 1, 32768))};
}

// Illustrator's PDF-compatible files keep their PostScript comments inside the PDF.
size_t embeddedProgram(std::string_view text) noexcept {
    for (auto at = text.find("%!PS-Adobe-"); at != text.npos; at = text.find("%!PS-Adobe-", at + 1))
        if (!at || text[at - 1] == '\n' || text[at - 1] == '\r') return at;
    return text.npos;
}

// Records of a metafile body (after its 18-byte header), counted from their own size fields before GDI sees any of
// them; counting stops one past the limit, at the end record, or at a size that does not fit.
size_t recordCount(Bytes body) noexcept {
    size_t at = 18, count = 0;
    while (count <= maxMetafileRecords && at + 6 <= body.size()) {
        const uint64_t size = uint64_t{raw::rd32(body, at, true)} * 2;
        ++count;
        if (size < 6 || size > body.size() - at || raw::rd16(body, at + 4, true) == 0) break;
        at += static_cast<size_t>(size);
    }
    return count;
}

void merge(Xmp& into, Xmp&& from) {
    if (into.title.empty()) into.title = std::move(from.title);
    if (into.creator.empty()) into.creator = std::move(from.creator);
    if (into.created.empty()) into.created = std::move(from.created);
    for (auto& thumbnail : from.thumbnails)
        if (into.thumbnails.size() < 4) into.thumbnails.push_back(std::move(thumbnail));
}

using Emf = wil::unique_any<HENHMETAFILE, decltype(&DeleteEnhMetaFile), DeleteEnhMetaFile>;

struct Playback {
    ULONGLONG deadline{};
    size_t records{};
    bool stopped{};
};

// Plays the records one by one so that a hostile metafile can be stopped by count and by time.
int CALLBACK playRecord(HDC dc, HANDLETABLE* handles, const ENHMETARECORD* record, int count, LPARAM data) {
    auto& playback = *reinterpret_cast<Playback*>(data);
    if (++playback.records > maxMetafileRecords || GetTickCount64() > playback.deadline) {
        playback.stopped = true;
        return 0;
    }
    PlayEnhMetaFileRecord(dc, handles, record, static_cast<UINT>(count));
    return 1;
}
}

size_t programStart(std::string_view text) noexcept {
    size_t i = text.starts_with("\xEF\xBB\xBF") ? 3 : 0;
    while (i < text.size() && i < 64 && static_cast<unsigned char>(text[i]) <= ' ') ++i;
    return text.substr(i).starts_with("%!") ? i : text.npos;
}

Layout analyze(raw::Source& src, Bytes prefix) {
    Layout layout;
    const uint64_t total = src.size();
    if (total < 4) return layout;
    const auto magic = raw::rd32(prefix, 0, true);
    uint64_t programAt = 0, programLength = total;
    if (magic == dosMagic && total >= dosHeaderSize) {
        layout.dos = true;
        const auto header = src.read(0, dosHeaderSize);
        if (!header || header->size() < dosHeaderSize) return layout;
        const Bytes h(*header);
        const auto program = section(h, 4, total);
        programAt = program.offset;
        programLength = program.length;
        if (const auto tiff = section(h, 20, total); tiff && tiff.length <= maxInput) {
            Preview p{Kind::tiff, tiff.offset, tiff.length};
            std::tie(p.width, p.height) = tiffSize(src, tiff.offset, tiff.length);
            layout.previews.push_back(std::move(p));
        }
        if (const auto wmf = section(h, 12, total); wmf && wmf.length <= maxMetafile && wmf.length >= placeableSize) {
            Preview p{Kind::wmf, wmf.offset, wmf.length};
            if (const auto start = src.read(wmf.offset, placeableSize)) std::tie(p.width, p.height) = metafileSize(*start);
            layout.previews.push_back(std::move(p));
        }
        if (!programLength) return layout;
    }

    const auto front = src.read(programAt, static_cast<size_t>(std::min(programLength, window)));
    if (!front) return layout;
    Buffer back;
    if (programLength > window) {
        const uint64_t from = std::max(window, programLength - window);
        if (auto tail = src.read(programAt + from, static_cast<size_t>(programLength - from))) back = std::move(*tail);
    }
    const auto head = chars(*front), tail = chars(back);
    layout.pdf = head.starts_with("%PDF-");

    // Descriptive comments: the program header, with the last "%%Trailer" of the program for values left "(atend)".
    auto start = layout.pdf ? embeddedProgram(head) : programStart(head);
    std::string_view source = head;
    if (start == head.npos && layout.pdf && !tail.empty()) {
        start = embeddedProgram(tail);
        source = tail;
    }
    const auto& ending = tail.empty() ? head : tail;
    const auto trailer = ending.substr(ending.size() > trailerBytes ? ending.size() - trailerBytes : 0);
    if (start != source.npos) layout.dsc = parseDsc(source.substr(start), trailer);

    if (!layout.pdf) {
        if (const auto bitmap = parsePreview(head); bitmap && layout.previews.size() < maxPreviews) {
            Preview p{Kind::text};
            p.width = bitmap->width;
            p.height = bitmap->height;
            p.depth = bitmap->depth;
            p.data = bitmap->rows;
            layout.previews.push_back(std::move(p));
        }
    }

    Xmp xmp = parseXmp(head);
    if ((xmp.thumbnails.empty() || xmp.title.empty()) && !tail.empty()) merge(xmp, parseXmp(tail));
    for (auto& thumbnail : xmp.thumbnails) {
        if (layout.previews.size() >= maxPreviews) break;
        Preview p{Kind::xmp};
        p.width = thumbnail.width;
        p.height = thumbnail.height;
        p.data = std::move(thumbnail.jpeg);
        layout.previews.push_back(std::move(p));
    }
    xmp.thumbnails.clear();
    layout.xmp = std::move(xmp);
    return layout;
}

std::vector<size_t> tryOrder(const Layout& layout, UINT side) {
    const auto& list = layout.previews;
    std::vector<size_t> order(list.size());
    std::iota(order.begin(), order.end(), size_t{0});
    const auto enough = [&](size_t i) { return list[i].longest() >= side; };
    std::ranges::stable_sort(order, [&](size_t a, size_t b) {
        const bool metafileA = list[a].kind == Kind::wmf, metafileB = list[b].kind == Kind::wmf;
        if (metafileA != metafileB) return metafileB;
        if (enough(a) != enough(b)) return enough(a);
        return enough(a) ? list[a].longest() < list[b].longest() : list[a].longest() > list[b].longest();
    });
    return order;
}

Result<Bitmap> renderMetafile(Bytes wmf, UINT side) try {
    const auto [naturalW, naturalH] = metafileSize(wmf);
    if (!naturalW || wmf.size() > maxMetafile || !side) return fail("Invalid or unsupported image");
    const int inch = static_cast<int>(raw::rd16(wmf, 14, true));
    const auto extent = [&](int from, int to) {
        return static_cast<LONG>(std::max(1, std::abs(signedWord(wmf, static_cast<size_t>(to)) -
                                                       signedWord(wmf, static_cast<size_t>(from))) * 2540 / inch));
    };
    METAFILEPICT picture{};
    picture.mm = MM_ANISOTROPIC;
    picture.xExt = extent(6, 10);
    picture.yExt = extent(8, 12);
    const Bytes body = wmf.subspan(placeableSize);
    if (recordCount(body) > maxMetafileRecords) return fail("Invalid or unsupported image");
    Emf metafile(SetWinMetaFileBits(static_cast<UINT>(body.size()), reinterpret_cast<const BYTE*>(body.data()),
                                    nullptr, &picture));
    if (!metafile) return fail("Invalid or unsupported image", HRESULT_FROM_WIN32(GetLastError()));
    ENHMETAHEADER header{};
    if (!GetEnhMetaFileHeader(metafile.get(), sizeof(header), &header) || header.nRecords > maxMetafileRecords)
        return fail("Invalid or unsupported image");

    const UINT target = std::min<UINT>(side, 1024);
    const UINT longest = std::max(naturalW, naturalH);
    const UINT w = std::max<UINT>(1, static_cast<UINT>(uint64_t(naturalW) * target / longest));
    const UINT h = std::max<UINT>(1, static_cast<UINT>(uint64_t(naturalH) * target / longest));
    auto bitmap = dib(w, h);
    std::memset(bitmap.bits, 0xFF, size_t(w) * h * 4);
    wil::unique_hdc dc(CreateCompatibleDC(nullptr));
    THROW_LAST_ERROR_IF(!dc);
    {
        const auto selected = wil::SelectObject(dc.get(), bitmap.handle.get());
        Playback playback{GetTickCount64() + metafileMilliseconds};
        const RECT area{0, 0, static_cast<LONG>(w), static_cast<LONG>(h)};
        EnumEnhMetaFile(dc.get(), metafile.get(), playRecord, &playback, &area);
        GdiFlush();
        if (playback.stopped) return fail("Invalid or unsupported image", E_FAIL);
    }
    for (size_t i = 3; i < size_t(w) * h * 4; i += 4) bitmap.bits[i] = 255;
    return bitmap;
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported image", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory while decoding", E_OUTOFMEMORY);
}

Result<Bitmap> load(raw::Source& src, const Preview& preview, UINT side) try {
    const auto decode = [&](Bytes encoded) -> Result<Bitmap> {
        auto image = decodeImage(encoded);
        if (!image) return std::unexpected(image.error());
        return scale(image->get(), side);
    };
    switch (preview.kind) {
    case Kind::xmp: return decode(preview.data);
    case Kind::tiff:
    case Kind::wmf: {
        auto data = src.read(preview.offset, static_cast<size_t>(preview.length));
        if (!data) return std::unexpected(data.error());
        if (data->size() != preview.length) return fail("Unsupported or corrupt embedded image");
        return preview.kind == Kind::tiff ? decode(*data) : renderMetafile(*data, side);
    }
    case Kind::text: {
        const auto gray = grayPixels(preview.width, preview.height, preview.depth, preview.data);
        if (gray.empty()) return fail("Unsupported or corrupt embedded image");
        wil::com_ptr<IWICBitmap> bitmap;
        THROW_IF_FAILED(imaging()->CreateBitmapFromMemory(preview.width, preview.height, GUID_WICPixelFormat8bppGray,
            preview.width, static_cast<UINT>(gray.size()), const_cast<BYTE*>(reinterpret_cast<const BYTE*>(gray.data())),
            bitmap.put()));
        return scale(bitmap.get(), side);
    }
    }
    return fail("Unsupported or corrupt embedded image");
} catch (const wil::ResultException& e) {
    return fail("Unsupported or corrupt embedded image", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory while decoding", E_OUTOFMEMORY);
}
}
