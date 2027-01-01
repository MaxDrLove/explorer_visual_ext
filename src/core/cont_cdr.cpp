#include "cont_cdr.h"
#include "tools.h"
#include <set>

#if ENABLE_EXTRA_CODECS
namespace eve::cont {
namespace {
constexpr size_t maxMetadata = MiB, maxPreview = 8 * MiB, maxZipEntries = 4096;
constexpr uint64_t riffBudget = 32 * MiB;
constexpr int maxRiffChunks = 4096, maxRiffDepth = 8, maxZipAttempts = 6;

std::wstring corelName(uint64_t stored) {
    const auto major = stored / 100;
    if (!major || major > 40) return L"CorelDRAW";
    if (major < 13) return L"CorelDRAW " + std::to_wstring(major);
    return major < 19 ? L"CorelDRAW X" + std::to_wstring(major - 10) : L"CorelDRAW " + std::to_wstring(major + 1998);
}

// "2016-12-08T16:45:37+02:00" -> "2016-12-08 16:45".
std::wstring shortDate(std::wstring_view text) {
    auto shown = clean(text, 40);
    if (shown.size() >= 16 && shown[10] == L'T') {
        shown[10] = L' ';
        shown.resize(16);
    }
    return shown;
}

std::string lower(std::string text) {
    for (auto& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

bool imageName(const std::string& name) {
    const auto low = lower(name);
    return low.find("thumbnail") != low.npos && (low.ends_with(".png") || low.ends_with(".bmp") || low.ends_with(".jpg") ||
                                                  low.ends_with(".jpeg"));
}

void addPreview(Info& info, wil::com_ptr<IWICBitmapSource> image) {
    UINT w{}, h{};
    image->GetSize(&w, &h);
    info.addMore(L"Preview size", dimensions(w, h));
    info.image = std::move(image);
}

// Both metadata dialects name the same facts: CorelDRAW X5/X6 without namespaces, X7 and later with dc:/cdr:/cdrinfo:
// prefixes, which the parser drops. Free text is a plain element in the first and an rdf:Alt/Seq list in the second.
void describe(Info& info, const XmlDocument& xml) {
    const auto text = [&](std::wstring_view plain, std::wstring_view listed) {
        auto value = xml.text(plain);
        if (value.empty())
            if (const auto items = xml.items(listed); !items.empty()) value = items.front();
        return value;
    };
    const auto joined = [](const std::vector<std::wstring>& items, size_t limit) {
        std::wstring out;
        for (size_t i = 0; i < items.size() && i < limit; ++i) out += (out.empty() ? L"" : L", ") + clean(items[i], 40);
        return out;
    };
    const auto names = [&](std::wstring_view key, size_t limit) {
        auto plain = xml.text(key);
        return plain.empty() ? joined(xml.items(key), limit) : plain;
    };
    auto product = clean(xml.text(L"ProductName"), 60);
    if (product.empty())
        for (const std::wstring_view key : {L"CoreVersion", L"AppVersion"})
            if (const auto stored = whole(xml.text(key), 100000); stored && product.empty()) product = corelName(*stored);
    info.add(L"Application", product);
    if (const auto pages = whole(xml.text(L"NumPages"), 100000)) info.add(L"Pages", std::to_wstring(*pages));
    if (const auto layers = whole(xml.text(L"NumLayers"), 100000)) info.add(L"Layers", std::to_wstring(*layers));
    // Page sizes are stored in tenths of a micrometre.
    const auto width = whole(xml.text(L"PageWidth"), UINT32_MAX), height = whole(xml.text(L"PageHeight"), UINT32_MAX);
    if (width && height && *width && *height) {
        auto size = decimal(double(*width) / 10000, 1) + L" x " + decimal(double(*height) / 10000, 1) + L" mm";
        if (const auto name = clean(xml.text(L"PageSizeName"), 20); !name.empty()) size = name + L" (" + size + L")";
        info.add(L"Page size", size);
    }
    info.add(L"Author", clean(text(L"Author", L"creator"), 80));
    info.addMore(L"Title", clean(text(L"Title", L"title"), 120));
    info.addMore(L"Last saved by", clean(xml.text(L"LastAuthor"), 80));
    info.addMore(L"Created", shortDate(xml.text(L"CreateDate")));
    info.addMore(L"Modified", shortDate(xml.text(L"ModifyDate")));
    info.addMore(L"Subject", clean(names(L"Subject", 4), 120));
    info.addMore(L"Keywords", clean(names(L"Keywords", 12), 160));
    info.addMore(L"Fonts", joined(xml.items(L"FontsUsed"), 8));
    info.comment = clean(text(L"Notes", L"Notes"), 400);
}

void readZip(const Document& doc, Info& info) {
    auto opened = ZipArchive::open(doc.stream, maxZipEntries);
    if (!opened) raise(opened.error().message, opened.error().hr);
    const ZipArchive& zip = *opened;
    const auto extract = [&](std::string_view name, size_t limit) -> std::optional<Buffer> {
        const auto* entry = zip.find(name, true);
        if (!entry || entry->size > limit) return std::nullopt;
        auto bytes = zip.extract(*entry, limit);
        if (!bytes) return std::nullopt;
        return std::move(*bytes);
    };
    const auto mimetype = extract("mimetype", 256);
    const bool corel = (mimetype && lower(std::string(chars(*mimetype))).find("corel") != std::string::npos) ||
                       zip.find("content/riffData.cdr", true) || zip.find("content/root.dat", true) ||
                       zip.find("META-INF/container.xml", true) || zip.find("metadata/metadata.xml", true);
    if (!corel) raise("Corrupt CorelDRAW file");

    std::vector<std::string> names;
    if (const auto container = extract("META-INF/container.xml", 256 * KiB))
        for (const auto& element : parseXml(*container, 256).elements) {
            const auto *kind = element.attribute(L"file-kind"), *path = element.attribute(L"full-path");
            if (element.name == L"rootfile" && kind && path && *kind == L"thumbnail") names.push_back(narrow(*path));
        }
    for (const char* fixed : {"previews/thumbnail.png", "metadata/thumbnails/thumbnail.bmp",
                              "metadata/thumbnails/thumbnail.png"})
        names.push_back(fixed);
    for (const auto& entry : zip.entries())
        if (imageName(entry.name)) names.push_back(entry.name);
    for (const char* page : {"previews/page1.png", "metadata/thumbnails/page1.bmp"}) names.push_back(page);
    std::set<size_t> tried;
    for (const auto& name : names) {
        const auto* entry = zip.find(name, true);
        if (!entry || !entry->size || entry->size > maxPreview || !tried.insert(entry->index).second) continue;
        if (tried.size() > maxZipAttempts) break;
        const auto bytes = zip.extract(*entry, maxPreview);
        if (!bytes) continue;
        if (auto image = decodeImage(*bytes)) {
            addPreview(info, std::move(*image));
            break;
        }
    }
    const auto metadata = extract("META-INF/metadata.xml", maxMetadata);
    if (const auto xml = metadata ? metadata : extract("metadata/metadata.xml", maxMetadata)) describe(info, parseXml(*xml));
}

// A DIB (header, palette, pixels) that is plausible enough to hand to WIC, wrapped in a BMP file header.
Buffer dibToBmp(Bytes dib) {
    if (dib.size() < 16) return {};
    const uint32_t headerSize = number(dib, 0, 4, true);
    if (headerSize != 12 && headerSize != 40 && headerSize != 52 && headerSize != 56 && headerSize != 108 &&
        headerSize != 124)
        return {};
    if (dib.size() < headerSize) return {};
    const bool core = headerSize == 12;
    const int64_t width = core ? int64_t(number(dib, 4, 2, true)) : int64_t(static_cast<int32_t>(number(dib, 4, 4, true)));
    const int64_t signedHeight =
        core ? int64_t(number(dib, 6, 2, true)) : int64_t(static_cast<int32_t>(number(dib, 8, 4, true)));
    const uint32_t planes = number(dib, core ? 8 : 12, 2, true), bits = number(dib, core ? 10 : 14, 2, true);
    const uint32_t compression = core ? 0 : number(dib, 16, 4, true), colors = core ? 0 : number(dib, 32, 4, true);
    const int64_t height = signedHeight < 0 ? -signedHeight : signedHeight;
    if (planes != 1 || width <= 0 || !height || compression > 3 || !validImage(static_cast<UINT>(width), static_cast<UINT>(height)))
        return {};
    if (bits != 1 && bits != 4 && bits != 8 && bits != 16 && bits != 24 && bits != 32) return {};
    uint64_t palette = bits <= 8 ? (colors ? colors : 1u << bits) : colors;
    if (palette > 256) return {};
    uint64_t pixels = headerSize + palette * (core ? 3 : 4) + (headerSize == 40 && compression == 3 ? 12 : 0);
    if (compression == 0 || compression == 3) {
        const uint64_t stride = (uint64_t(width) * bits + 31) / 32 * 4;
        if (pixels + stride * uint64_t(height) > dib.size()) return {};
    } else if (pixels >= dib.size()) {
        return {};
    }
    Buffer bmp(14 + dib.size());
    const auto put = [&](size_t at, uint32_t value) {
        for (int i = 0; i < 4; ++i) bmp[at + i] = static_cast<std::byte>(value >> (8 * i));
    };
    bmp[0] = static_cast<std::byte>('B');
    bmp[1] = static_cast<std::byte>('M');
    put(2, static_cast<uint32_t>(bmp.size()));
    put(10, static_cast<uint32_t>(14 + pixels));
    std::ranges::copy(dib, bmp.begin() + 14);
    return bmp;
}

struct Riff {
    uint32_t version = 0;
    Buffer bmp;
    int chunks = maxRiffChunks;
};

bool previewChunk(std::string_view id) { return id == "DISP" || id == "bmp " || id == "icon" || id == "thmb"; }

// Walks the chunk headers only (8 bytes each, read-ahead does the rest) and reads the bodies of the few that can hold
// a preview. The DIB sits at the start of the body or after a small header such as the DISP clipboard-format word.
void walk(Ranged& ranged, uint64_t at, uint64_t end, int depth, Riff& out, const Deadline& deadline) {
    while (at + 8 <= end && out.chunks > 0 && out.bmp.empty()) {
        --out.chunks;
        deadline.check();
        const auto head = ranged.read(at, 8);
        const std::string id(chars(head).substr(0, 4));
        const uint64_t size = number(head, 4, 4, true), body = at + 8;
        if (size > end - body) break;
        if (id == "vrsn" && size >= 2) {
            out.version = number(ranged.read(body, 2), 0, 2, true);
        } else if ((id == "LIST" || id == "RIFF") && size >= 4) {
            if (depth < maxRiffDepth) walk(ranged, body + 4, body + size, depth + 1, out, deadline);
        } else if (previewChunk(id) && size >= 16 && size <= maxPreview) {
            const auto data = ranged.read(body, static_cast<size_t>(size));
            for (const size_t skip : {0, 4, 8, 12, 16}) {
                if (skip + 16 > data.size()) break;
                out.bmp = dibToBmp(Bytes(data).subspan(skip));
                if (!out.bmp.empty()) break;
            }
        }
        at = body + size + (size & 1);
    }
}

void readRiff(const Document& doc, Info& info) {
    Ranged ranged(doc, riffBudget);
    const Deadline deadline;
    Riff riff;
    const uint64_t declared = number(doc.data, 4, 4, true);
    const uint64_t end = declared >= 4 && declared + 8 <= ranged.size() ? declared + 8 : ranged.size();
    try {
        walk(ranged, 12, end, 0, riff, deadline);
    } catch (const Failure&) {
        // A damaged or oversized file keeps what was found before the problem.
    }
    if (riff.version) info.add(L"Application", corelName(riff.version));
    if (!riff.bmp.empty())
        if (auto image = decodeImage(riff.bmp)) addPreview(info, std::move(*image));
}
}

Result<Info> readCdr(const Document& doc) {
    return guarded([&]() -> Result<Info> {
        if (!cdrProbe(doc.data)) raise("Corrupt CorelDRAW file");
        Info info;
        info.title = L"CorelDRAW";
        if (startsWith(doc.data, "RIFF")) readRiff(doc, info);
        else readZip(doc, info);
        if (!info.image) info.add(L"Note", std::wstring(doc.language.text(L"No embedded preview found")));
        return info;
    });
}
}
#endif
