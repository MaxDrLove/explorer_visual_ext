#include "archive_tree.h"
#include "card.h"
#include "graphics.h"
#include "groups.h"
#include "rar_reader.h"
#include "sevenzip_archive.h"
#include "tar.h"
#include "tools.h"
#include <miniz.h>
#include <optional>

// Comic archives: .cbz (ZIP), .cbr (RAR), .cb7 (7z) and .cbt (tar) of page images. The first page is the cover and
// ComicInfo.xml adds the metadata; no other page is decoded. The container is recognised by its content, so a .cbr that
// is really a ZIP still opens. Every read is bounded in size and time.
#if ENABLE_EBOOK
namespace eve {
namespace {
constexpr size_t coverLimit = 24 * MiB, infoLimit = MiB, maxCandidates = 3, maxListed = 64;
constexpr UINT coverSide = 2048;   // the cover is kept at this size: sharp for the largest preview, cheap to hold
constexpr uint64_t coverReach = 64 * MiB, infoReach = 8 * MiB;   // how much of a solid 7z block may be decoded
constexpr unsigned scanBudgetMs = 800, workBudgetMs = 1500, stepBudgetMs = 900;
constexpr HRESULT needsDecompression = HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);

constexpr std::wstring_view noteEncrypted = L"Encrypted file names",
    noteVolume = L"Multi-volume archive: only this part is listed",
    notePartial = L"Truncated or damaged archive: the listing is partial",
    noteMany = L"Too many entries: the listing is partial",
    noteSlow = L"Time limit reached: the listing is partial",
    noteEmpty = L"No pages found";

struct Item {
    std::wstring name;
    uint64_t size{}, where{};   // where: entry index (ZIP, RAR, 7z) or data offset (tar)
};

class Container {
public:
    virtual ~Container() = default;
    // The whole content of an item of at most `limit` bytes. `reach` bounds how much of a solid block may be decoded
    // and `budgetMs` how long that may take; a RAR item that needs a decompressor fails with needsDecompression.
    [[nodiscard]] virtual Result<Buffer> read(const Item& item, size_t limit, uint64_t reach, unsigned budgetMs) const = 0;
    std::wstring format;
    std::vector<Item> files;                // regular files in archive order
    std::vector<std::wstring_view> notes;   // English, translated when drawn

    void note(std::wstring_view text) {
        if (!std::ranges::contains(notes, text)) notes.push_back(text);
    }
};

class ZipContainer final : public Container {
    ZipArchive zip_;
public:
    explicit ZipContainer(ZipArchive zip) : zip_(std::move(zip)) {
        format = L"ZIP";
        size_t index = 0;
        for (const auto& entry : zip_.entries()) {
            if (!entry.directory) files.push_back({archive::decodeName(entry.name), entry.size, index});
            ++index;
        }
    }
    Result<Buffer> read(const Item& item, size_t limit, uint64_t, unsigned) const override {
        return zip_.extract(zip_.entries()[static_cast<size_t>(item.where)], limit);
    }
};

class RarContainer final : public Container {
    std::shared_ptr<IByteStream> stream_;
    std::vector<rar::Entry> entries_;
public:
    RarContainer(std::shared_ptr<IByteStream> stream, rar::Archive archive)
        : stream_(std::move(stream)), entries_(std::move(archive.entries)) {
        format = archive.version == 5 ? L"RAR5" : L"RAR4";
        bool split = false;
        for (size_t i = 0; i < entries_.size(); ++i) {
            split |= entries_[i].split;
            if (!entries_[i].directory) files.push_back({entries_[i].name, entries_[i].size, i});
        }
        if (archive.volume || archive.moreVolumes || split) note(noteVolume);
        switch (archive.stop) {
        case rar::Stop::encryptedNames: note(noteEncrypted); break;
        case rar::Stop::damaged:
        case rar::Stop::truncated: note(notePartial); break;
        case rar::Stop::limit: note(noteMany); break;
        case rar::Stop::time: note(noteSlow); break;
        case rar::Stop::end: break;
        }
    }
    // Only stored (method 0) items can be read without a decompressor.
    Result<Buffer> read(const Item& item, size_t limit, uint64_t, unsigned) const override {
        const rar::Entry& e = entries_[static_cast<size_t>(item.where)];
        if (e.encrypted) return fail("Encrypted archive entry", E_ACCESSDENIED);
        if (!e.stored) return fail("Compressed entry", needsDecompression);
        if (e.size != e.packed) return fail("Invalid or unsupported RAR archive");
        if (e.size > limit) return fail("Archive entry too large", E_OUTOFMEMORY);
        auto data = stream_->read(e.dataOffset, static_cast<size_t>(e.size));
        if (!data) return data;
        if (e.hasCrc &&
            static_cast<uint32_t>(mz_crc32(0, reinterpret_cast<const unsigned char*>(data->data()), data->size())) != e.crc)
            return fail("Invalid or unsupported RAR archive");
        return data;
    }
};

class SevenContainer final : public Container {
    sevenzip::Archive archive_;
public:
    explicit SevenContainer(sevenzip::Archive archive) : archive_(std::move(archive)) {
        format = L"7z";
        const auto entries = archive_.entries();
        for (size_t i = 0; i < entries.size(); ++i)
            if (!entries[i].directory) files.push_back({entries[i].name, entries[i].size, i});
        if (archive_.encryptedNames()) note(noteEncrypted);
        if (archive_.damaged()) note(notePartial);
        if (archive_.limited()) note(noteMany);
        if (archive_.timedOut()) note(noteSlow);
    }
    Result<Buffer> read(const Item& item, size_t limit, uint64_t reach, unsigned budgetMs) const override {
        return archive_.extract(static_cast<size_t>(item.where), limit, reach, budgetMs);
    }
};

// Tar headers are walked with ranged reads; a page is a run of bytes at a known offset.
class TarContainer final : public Container {
    std::shared_ptr<IByteStream> stream_;

    static bool number(Bytes b, size_t at, size_t length, uint64_t& value) {
        value = 0;
        if (octet(b, at) & 0x80) {   // GNU base-256
            if (octet(b, at) & 0x40) return false;
            value = octet(b, at) & 0x3f;
            for (size_t i = 1; i < length; ++i) {
                if (value >> 55) return false;
                value = (value << 8) | octet(b, at + i);
            }
            return true;
        }
        size_t i = 0;
        while (i < length && octet(b, at + i) == ' ') ++i;
        for (; i < length; ++i) {
            const unsigned c = octet(b, at + i);
            if (c == ' ' || c == 0) break;
            if (c < '0' || c > '7' || value >> 60) return false;
            value = value * 8 + (c - '0');
        }
        return true;
    }
    static std::string_view field(Bytes b, size_t at, size_t length) {
        const auto all = chars(b).substr(at, length);
        return all.substr(0, all.find('\0'));
    }
    // "<length> <key>=<value>\n" records; only the path and the size matter.
    static void pax(std::string_view records, std::string& path, std::optional<uint64_t>& size) {
        while (!records.empty()) {
            const auto space = records.find(' ');
            if (space == 0 || space == records.npos || space > 19) return;
            uint64_t length = 0;
            for (const char c : records.substr(0, space)) {
                if (c < '0' || c > '9') return;
                length = length * 10 + static_cast<uint64_t>(c - '0');
            }
            if (length <= space + 1 || length > records.size()) return;
            auto record = records.substr(space + 1, length - space - 1);
            records.remove_prefix(static_cast<size_t>(length));
            if (record.ends_with('\n')) record.remove_suffix(1);
            const auto equals = record.find('=');
            if (equals == record.npos) continue;
            const auto key = record.substr(0, equals), value = record.substr(equals + 1);
            if (key == "path") {
                path = value;
            } else if (key == "size" && !value.empty() && value.size() <= 19 &&
                       std::ranges::all_of(value, [](char c) { return c >= '0' && c <= '9'; })) {
                uint64_t n = 0;
                for (const char c : value) n = n * 10 + static_cast<uint64_t>(c - '0');
                size = n;
            }
        }
    }
    void scan() {
        constexpr uint64_t block = 512;
        constexpr size_t longNameLimit = 65536, paxLimit = MiB;
        const uint64_t total = stream_->size(), deadline = GetTickCount64() + scanBudgetMs;
        std::string longName, paxPath;
        std::optional<uint64_t> paxSize;
        uint64_t pos = 0;
        while (pos <= total && total - pos >= block) {
            if (GetTickCount64() > deadline) return note(noteSlow);
            if (files.size() >= archive::maxEntries) return note(noteMany);
            auto head = stream_->read(pos, block);
            if (!head) return note(notePartial);
            const Bytes b{*head};
            if (std::ranges::all_of(b, [](std::byte x) { return x == std::byte{0}; })) return;   // end marker
            uint64_t size{};
            if (!archive::TarReader::looksLikeHeader(b) || !number(b, 124, 12, size) || size > total) return note(notePartial);
            const uint64_t data = pos + block;
            const char type = static_cast<char>(octet(b, 156));
            const uint64_t padded = (size + block - 1) / block * block;
            if (type == 'L' || type == 'x' || type == 'g' || type == 'K') {
                if (size > total - data) return note(notePartial);
                if (type == 'L' || type == 'x') {
                    if (size > (type == 'L' ? longNameLimit : paxLimit)) return note(notePartial);
                    auto payload = stream_->read(data, static_cast<size_t>(size));
                    if (!payload) return note(notePartial);
                    const auto text = chars(*payload);
                    if (type == 'L') longName = text.substr(0, text.find('\0'));
                    else pax(text, paxPath, paxSize);
                }
                pos = data + padded;
                continue;
            }
            const uint64_t stored = paxSize.value_or(size);
            const bool noData = type == '1' || type == '2' || type == '3' || type == '4' || type == '5' || type == '6';
            const bool regular = type == '0' || type == '\0' || type == '7';
            std::string name(field(b, 0, 100));
            if (chars(b).substr(257, 6) == "ustar\0"sv)
                if (const auto prefix = field(b, 345, 155); !prefix.empty()) name = std::string(prefix) + '/' + name;
            if (!longName.empty()) name = std::move(longName);
            else if (!paxPath.empty()) name = std::move(paxPath);
            longName.clear();
            paxPath.clear();
            paxSize.reset();
            if (!noData && stored > total - data) return note(notePartial);   // the data runs past the end
            if (regular) files.push_back({archive::decodeName(name, 1252), stored, data});
            const uint64_t skipped = noData ? 0 : (stored + block - 1) / block * block;
            pos = data + skipped;
        }
    }
public:
    explicit TarContainer(std::shared_ptr<IByteStream> stream) : stream_(std::move(stream)) {
        format = L"TAR";
        scan();
    }
    Result<Buffer> read(const Item& item, size_t limit, uint64_t, unsigned) const override {
        if (item.size > limit) return fail("Archive entry too large", E_OUTOFMEMORY);
        return stream_->read(item.where, static_cast<size_t>(item.size));
    }
};

enum class Kind : uint8_t { none, zip, rar, sevenZip, tar };
Kind kindOf(Bytes prefix) noexcept {
    const std::string_view head = chars(prefix);
    if (head.starts_with("PK\x03\x04"sv) || head.starts_with("PK\x05\x06"sv) || head.starts_with("PK\x07\x08"sv))
        return Kind::zip;
    if (rar::looksLikeRar(prefix)) return Kind::rar;
    if (sevenzip::looksLike7z(prefix)) return Kind::sevenZip;
    if (prefix.size() >= 512 && archive::TarReader::looksLikeHeader(prefix.first(512))) return Kind::tar;
    return Kind::none;
}

Result<std::unique_ptr<Container>> openContainer(const Document& doc) {
    if (!doc.stream) return fail("Invalid or unsupported comic archive");
    switch (kindOf(doc.data)) {
    case Kind::zip: {
        auto zip = ZipArchive::open(doc.stream, archive::maxEntries);
        if (!zip) return std::unexpected(zip.error());
        return std::make_unique<ZipContainer>(std::move(*zip));
    }
    case Kind::rar: {
        auto packed = rar::read(*doc.stream, archive::maxEntries, scanBudgetMs);
        if (!packed) return std::unexpected(packed.error());
        return std::make_unique<RarContainer>(doc.stream, std::move(*packed));
    }
    case Kind::sevenZip: {
        auto packed = sevenzip::Archive::open(doc.stream, archive::maxEntries, scanBudgetMs);
        if (!packed) return std::unexpected(packed.error());
        return std::make_unique<SevenContainer>(std::move(*packed));
    }
    case Kind::tar: return std::make_unique<TarContainer>(doc.stream);
    case Kind::none: break;
    }
    return fail("Content does not match extension");
}

enum Key : size_t { kSeries, kNumber, kTitle, kWriter, kPublisher, kYear, kGenre, kSummary, kKeys };
// The ComicInfo.xml element names, which double as the English row labels.
constexpr std::array<std::wstring_view, kKeys> infoKeys{L"Series", L"Number", L"Title", L"Writer", L"Publisher",
                                                        L"Year", L"Genre", L"Summary"};
enum class Status : uint8_t { ready, compressed, encrypted, unreadable };

struct Comic {
    std::wstring format;
    std::vector<Item> pages;                // the first pages in reading order (at most maxListed)
    size_t count{};                         // every page
    uint64_t bytes{};                       // their total size
    std::array<std::wstring, kKeys> info;
    wil::com_ptr<IWICBitmapSource> cover;
    UINT width{}, height{};
    Status status{Status::unreadable};
    std::vector<std::wstring_view> notes;
};

bool sameName(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) ==
           CSTR_EQUAL;
}
std::wstring_view lastPart(std::wstring_view path) {
    const auto cut = path.find_last_of(L"/\\");
    return cut == path.npos ? path : path.substr(cut + 1);
}
// macOS resource forks and Windows/Finder thumbnail caches are not pages.
bool clutter(std::wstring_view path) {
    for (size_t start = 0, i = 0; i <= path.size(); ++i) {
        if (i < path.size() && path[i] != L'/' && path[i] != L'\\') continue;
        const auto part = path.substr(start, i - start);
        start = i + 1;
        if (sameName(part, L"__MACOSX")) return true;
        if (i == path.size() && (part.starts_with(L"._") || sameName(part, L"Thumbs.db") || sameName(part, L".DS_Store")))
            return true;
    }
    return false;
}

std::wstring tidy(std::wstring_view text, size_t limit) {
    std::wstring out;
    bool gap = false;
    for (const wchar_t c : text) {
        if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n') {
            gap = !out.empty();
            continue;
        }
        if (out.size() >= limit) {
            out += L'…';
            break;
        }
        if (gap) out += L' ';
        gap = false;
        const bool hidden = c < 0x20 || c == 0x7f || c == 0x061c || c == 0x200e || c == 0x200f ||
                            (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069);
        out += hidden ? L'?' : c;
    }
    return out;
}

// The first value of each known child of the root element; anything malformed just yields fewer fields.
std::array<std::wstring, kKeys> parseInfo(Bytes xml) try {
    std::array<std::wstring, kKeys> values;
    if (xml.empty() || xml.size() > infoLimit) return values;
    const auto reader = xmlReader(xml);
    std::wstring text;
    size_t capture = kKeys;
    size_t open = 0, captureOpen = 0;   // elements opened and not yet closed
    XmlNodeType type{};
    for (size_t nodes = 0; nodes < 50000 && reader->Read(&type) == S_OK; ++nodes) {
        if (type == XmlNodeType_Element) {
            const bool empty = reader->IsEmptyElement() != FALSE;
            if (!empty) ++open;
            if (capture != kKeys || open != (empty ? 1u : 2u)) continue;   // only the direct children of the root
            const WCHAR* name = nullptr;
            UINT length = 0;
            if (FAILED(reader->GetLocalName(&name, &length))) continue;
            const auto key = std::ranges::find(infoKeys, std::wstring_view(name, length));
            if (key == infoKeys.end()) continue;
            const auto index = static_cast<size_t>(key - infoKeys.begin());
            if (!values[index].empty() || empty) continue;
            capture = index;
            captureOpen = open;
            text.clear();
        } else if ((type == XmlNodeType_Text || type == XmlNodeType_CDATA) && capture != kKeys) {
            const WCHAR* value = nullptr;
            UINT length = 0;
            if (SUCCEEDED(reader->GetValue(&value, &length)) && text.size() < 4096)
                text.append(value, std::min<size_t>(length, 4096 - text.size()));
        } else if (type == XmlNodeType_EndElement) {
            if (capture != kKeys && open == captureOpen) {
                values[capture] = tidy(text, capture == kSummary ? 600 : 200);
                capture = kKeys;
            }
            if (open) --open;
        }
    }
    return values;
} catch (...) {
    return {};
}

size_t depthOf(std::wstring_view path) {
    return static_cast<size_t>(std::ranges::count_if(path, [](wchar_t c) { return c == L'/' || c == L'\\'; }));
}

// Decodes the picture now and keeps it at most coverSide wide. A page whose header is fine but whose data is damaged
// fails here, so the next page can take its place, and the renders that follow do not decode it again.
wil::com_ptr<IWICBitmapSource> keepPixels(IWICBitmapSource* source, UINT w, UINT h) {
    auto wic = imaging();
    wil::com_ptr<IWICBitmapScaler> scaler;
    if (const auto longest = std::max(w, h); longest > coverSide) {
        w = std::max(1u, (w * coverSide + longest / 2) / longest);
        h = std::max(1u, (h * coverSide + longest / 2) / longest);
        THROW_IF_FAILED(wic->CreateBitmapScaler(scaler.put()));
        THROW_IF_FAILED(scaler->Initialize(source, w, h, WICBitmapInterpolationModeFant));
        source = scaler.get();
    }
    wil::com_ptr<IWICFormatConverter> converter;
    THROW_IF_FAILED(wic->CreateFormatConverter(converter.put()));
    THROW_IF_FAILED(converter->Initialize(source, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                          WICBitmapPaletteTypeCustom));
    wil::com_ptr<IWICBitmap> bitmap;
    THROW_IF_FAILED(wic->CreateBitmapFromSource(converter.get(), WICBitmapCacheOnLoad, bitmap.put()));
    return bitmap.query<IWICBitmapSource>();
}

Result<std::shared_ptr<Comic>> build(const Document& doc) {
    auto opened = openContainer(doc);
    if (!opened) return std::unexpected(opened.error());
    const Container& box = **opened;
    auto comic = std::make_shared<Comic>();
    comic->format = box.format;
    comic->notes = box.notes;

    std::vector<size_t> pages;
    std::optional<size_t> infoFile;
    for (size_t i = 0; i < box.files.size(); ++i) {
        const Item& item = box.files[i];
        if (clutter(item.name)) continue;
        if (isImageName(narrow(item.name))) {
            pages.push_back(i);
            comic->bytes += item.size;
        } else if (sameName(lastPart(item.name), L"ComicInfo.xml") &&
                   (!infoFile || depthOf(item.name) < depthOf(box.files[*infoFile].name))) {
            infoFile = i;
        }
    }
    comic->count = pages.size();
    const auto first = std::min(pages.size(), maxListed);
    std::ranges::partial_sort(pages, pages.begin() + static_cast<std::ptrdiff_t>(first), [&](size_t a, size_t b) {
        const auto& x = box.files[a].name;
        const auto& y = box.files[b].name;
        return naturalLess(x, y) || (!naturalLess(y, x) && a < b);
    });
    for (size_t i = 0; i < first; ++i) comic->pages.push_back(box.files[pages[i]]);
    if (pages.empty() && comic->notes.empty()) comic->notes.push_back(noteEmpty);

    const uint64_t deadline = GetTickCount64() + workBudgetMs;
    const auto remaining = [&]() -> unsigned {
        const uint64_t now = GetTickCount64();
        return now >= deadline ? 0u : static_cast<unsigned>(std::min<uint64_t>(deadline - now, stepBudgetMs));
    };
    for (size_t i = 0; i < std::min(comic->pages.size(), maxCandidates) && remaining(); ++i) {
        auto bytes = box.read(comic->pages[i], coverLimit, coverReach, remaining());
        if (!bytes) {
            // The pages after a compressed or encrypted first page would not be the cover.
            if (bytes.error().hr == needsDecompression) comic->status = Status::compressed;
            else if (bytes.error().hr == E_ACCESSDENIED) comic->status = Status::encrypted;
            else continue;
            break;
        }
        auto image = decodeImage(*bytes);
        if (!image) continue;   // corrupt, unsupported or above the pixel limit: try the next page
        UINT w = 0, h = 0;
        if (FAILED((*image)->GetSize(&w, &h))) continue;
        try {
            comic->cover = keepPixels(image->get(), w, h);
        } catch (const std::exception&) {
            continue;   // the header was readable but the picture is damaged
        }
        comic->width = w;
        comic->height = h;
        comic->status = Status::ready;
        break;
    }
    if (infoFile && box.files[*infoFile].size <= infoLimit && remaining())
        if (auto xml = box.read(box.files[*infoFile], infoLimit, infoReach, remaining()))
            comic->info = parseInfo(*xml);
    return comic;
}

Result<std::shared_ptr<const Comic>> comicOf(const Document& doc) {
    if (doc.cache) return std::static_pointer_cast<Comic>(doc.cache);
    auto built = build(doc);
    if (!built) return std::unexpected(built.error());
    doc.cache = *built;
    return std::shared_ptr<const Comic>(*built);
}

template<class Make>
auto guarded(Make&& make) -> decltype(make()) try {
    return make();
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported comic archive", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
} catch (const std::exception&) {
    return fail("Invalid or unsupported comic archive");
}

std::wstring text(const Document& doc, std::wstring_view english) {
    return std::wstring(doc.language.text(english));
}
std::wstring noteText(const Document& doc, const Comic& comic) {
    std::wstring joined;
    for (const auto note : comic.notes) joined += (joined.empty() ? L"" : L" | ") + text(doc, note);
    return joined;
}
std::wstring reasonText(const Document& doc, const Comic& comic) {
    switch (comic.status) {
    case Status::compressed: return text(doc, L"Not available: the first page is compressed");
    case Status::encrypted: return text(doc, L"Not available: the first page is encrypted");
    default: return text(doc, L"Not available: the first page cannot be decoded");
    }
}

// The header shows the title, or "series #number" when there is none.
CardSpec cardOf(const Document& doc, const Comic& comic) {
    CardSpec card{.image = comic.cover};
    const auto& info = comic.info;
    bool seriesInTitle = false;
    if (!info[kTitle].empty()) {
        card.title = info[kTitle];
    } else if (!info[kSeries].empty()) {
        card.title = info[kSeries] + (info[kNumber].empty() ? L"" : L" #" + info[kNumber]);
        seriesInTitle = true;
    }
    const auto row = [&](std::wstring_view label, const std::wstring& value) {
        if (!value.empty()) card.rows.push_back({text(doc, label), value});
    };
    if (!seriesInTitle) {
        row(infoKeys[kSeries], info[kSeries]);
        row(infoKeys[kNumber], info[kNumber]);
    }
    row(infoKeys[kWriter], info[kWriter]);
    row(infoKeys[kPublisher], info[kPublisher]);
    row(infoKeys[kYear], info[kYear]);
    row(L"Pages", std::to_wstring(comic.count));
    row(infoKeys[kGenre], info[kGenre]);
    row(infoKeys[kSummary], info[kSummary]);
    if (!comic.notes.empty()) card.rows.push_back({text(doc, L"Note"), noteText(doc, comic)});
    if (!comic.cover && comic.count) {
        card.rows.push_back({text(doc, L"Cover"), reasonText(doc, comic)});
        for (const Item& page : comic.pages) card.rows.push_back({page.name, sizeText(page.size, doc.language)});
        if (comic.count > comic.pages.size())
            card.rows.push_back({L"…", std::format(L"{} {}", comic.count - comic.pages.size(), text(doc, L"more items"))});
    }
    return card;
}

Properties propertiesOf(const Document& doc, const Comic& comic) {
    Properties p{.comment = std::format(L"{} {} | {}", comic.count, text(doc, comic.count == 1 ? L"page" : L"pages"),
                                        sizeText(comic.bytes, doc.language)),
                 .width = comic.width, .height = comic.height, .files = comic.count, .bytes = comic.bytes};
    p.details.emplace_back(L"Format", comic.format);
    const auto put = [&](std::wstring_view label, const std::wstring& value) {
        if (!value.empty()) p.details.emplace_back(text(doc, label), value);
    };
    for (size_t key = kSeries; key <= kYear; ++key) put(infoKeys[key], comic.info[key]);
    put(L"Pages", std::to_wstring(comic.count));
    put(infoKeys[kGenre], comic.info[kGenre]);
    put(infoKeys[kSummary], comic.info[kSummary]);
    if (!comic.cover && comic.count) put(L"Cover", reasonText(doc, comic));
    if (!comic.notes.empty()) put(L"Note", noteText(doc, comic));
    return p;
}

class ComicBookHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "ComicBookHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override { return groups::comicBook; }
    bool probe(std::string_view, Bytes prefix) const override { return kindOf(prefix) != Kind::none; }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        return guarded([&]() -> Result<Bitmap> {
            auto comic = comicOf(doc);
            if (!comic) return std::unexpected(comic.error());
            CardSpec card{.image = (*comic)->cover};
            return drawCard(doc, side, false, card);
        });
    }
    Result<Bitmap> render_preview(const Document& doc, UINT side) const override {
        return guarded([&]() -> Result<Bitmap> {
            auto comic = comicOf(doc);
            if (!comic) return std::unexpected(comic.error());
            return drawCard(doc, side, true, cardOf(doc, **comic));
        });
    }
    Result<Properties> read_properties(const Document& doc) const override {
        return guarded([&]() -> Result<Properties> {
            auto comic = comicOf(doc);
            if (!comic) return std::unexpected(comic.error());
            return propertiesOf(doc, **comic);
        });
    }
};
}
const IFormatHandler& comicBook() { static ComicBookHandler h; return h; }
}
#endif
