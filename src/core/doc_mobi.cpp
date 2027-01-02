#include "doc_books.h"

#if ENABLE_EBOOK
#include <map>
#include <set>

namespace eve::doc {
namespace {
constexpr size_t maxRecord0 = MiB, maxScan = 256, maxDecodes = 4;
constexpr uint32_t absent = 0xFFFFFFFF;

namespace exth {
constexpr uint32_t author = 100, publisher = 101, description = 103, isbn = 104, subject = 105, published = 106,
                   asin = 113, kf8Boundary = 121, coverOffset = 201, thumbOffset = 202, updatedTitle = 503,
                   asinAlt = 504, language = 524;
}

uint32_t be32(Bytes b, size_t at) { return number(b, at, 4); }
uint32_t be16(Bytes b, size_t at) { return number(b, at, 2); }
Bytes bytesOf(const std::string& s) { return {reinterpret_cast<const std::byte*>(s.data()), s.size()}; }

struct Palm {
    struct Range {
        uint64_t begin, size;
    };
    uint64_t total{};
    std::vector<uint32_t> offsets;   // start of every record
    std::string name;
    bool palmdoc{};                  // plain PalmDOC text without a MOBI header

    [[nodiscard]] std::optional<Range> range(uint64_t index) const {
        if (index >= offsets.size()) return std::nullopt;
        // A download cut off inside a record keeps the part that is there; records that start past the end are gone.
        const uint64_t begin = offsets[index], end = std::min(index + 1 < offsets.size() ? uint64_t{offsets[index + 1]} : total, total);
        if (begin > total || end < begin) return std::nullopt;
        return Range{begin, end - begin};
    }
    [[nodiscard]] Result<Buffer> read(const IByteStream& stream, uint64_t index, size_t limit) const {
        const auto span = range(index);
        if (!span || span->size > limit) return fail("Invalid or unsupported document");
        return stream.read(span->begin, static_cast<size_t>(span->size));
    }
};

Result<Palm> openPalm(const Document& doc) {
    const Bytes head = doc.data;
    if (head.size() < 78) return fail("Content does not match extension");
    const auto kind = chars(head).substr(60, 8);
    if (kind != "BOOKMOBI" && kind != "TEXtREAd") return fail("Content does not match extension");
    const size_t count = be16(head, 76);
    if (!count) return fail("Invalid or unsupported document");
    Palm palm;
    palm.total = doc.stream->size();
    palm.palmdoc = kind == "TEXtREAd";
    const auto name = chars(head).substr(0, 32);
    palm.name = std::string(name.substr(0, name.find('\0')));
    auto list = doc.stream->read(78, count * 8);
    if (!list) return std::unexpected(list.error());
    palm.offsets.reserve(count);
    for (size_t i = 0; i < count; ++i) palm.offsets.push_back(be32(*list, i * 8));
    return palm;
}

struct Header {
    bool mobi{};
    uint32_t compression{}, encryption{}, textLength{}, textRecords{}, encoding{1252}, version{}, locale{};
    uint32_t firstImage{absent};
    std::string fullName;
    std::multimap<uint32_t, std::string> exth;   // raw bytes of every EXTH record
};

// Record 0: the 16-byte PalmDOC header, the MOBI header and the EXTH block that follows it.
Header parseHeader(Bytes rec) {
    Header h;
    if (rec.size() < 16) return h;
    h.compression = be16(rec, 0);
    h.textLength = be32(rec, 4);
    h.textRecords = be16(rec, 8);
    h.encryption = be16(rec, 12);
    if (rec.size() < 24 || chars(rec).substr(16, 4) != "MOBI") return h;
    h.mobi = true;
    const size_t length = be32(rec, 20), end = std::min<size_t>(rec.size(), 16 + length);
    const auto field = [&](size_t at) { return at + 4 <= end ? std::optional<uint32_t>(be32(rec, at)) : std::nullopt; };
    h.encoding = field(0x1C).value_or(1252);
    h.version = field(0x24).value_or(0);
    h.locale = field(0x5C).value_or(0);
    h.firstImage = field(0x6C).value_or(absent);
    const auto nameAt = field(0x54), nameSize = field(0x58);
    if (nameAt && nameSize && *nameSize <= 1024 && *nameAt <= rec.size() && *nameSize <= rec.size() - *nameAt)
        h.fullName = std::string(chars(rec).substr(*nameAt, *nameSize));
    const size_t block = 16 + length;
    if (block + 12 <= rec.size() && chars(rec).substr(block, 4) == "EXTH") {
        const size_t blockEnd = std::min<size_t>(rec.size(), block + be32(rec, block + 4));
        size_t count = std::min<uint32_t>(be32(rec, block + 8), 1024), at = block + 12;
        for (; count && at + 8 <= blockEnd; --count) {
            const size_t size = be32(rec, at + 4);
            if (size < 8 || size > blockEnd - at) break;
            h.exth.emplace(be32(rec, at), std::string(chars(rec).substr(at + 8, size - 8)));
            at += size;
        }
    }
    return h;
}

std::string utf8Of(const Header& h, std::string_view raw) {
    return h.encoding == 65001 ? std::string(raw) : convertToUtf8(raw, 1252);
}
std::optional<uint32_t> exthNumber(const Header& h, uint32_t type) {
    const auto it = h.exth.find(type);
    if (it == h.exth.end() || it->second.size() != 4) return std::nullopt;
    return be32(bytesOf(it->second), 0);
}
// Every record of that type, joined.
std::string exthText(const Header& h, uint32_t type, size_t most = 8) {
    std::string out;
    size_t taken = 0;
    const auto [first, last] = h.exth.equal_range(type);
    for (auto it = first; it != last && taken < most; ++it, ++taken) {
        const auto text = utf8Of(h, it->second);
        if (!trim(text).empty()) out += (out.empty() ? "" : ", ") + text;
    }
    return out;
}
std::string languageOf(const Header& h) {
    if (auto tag = exthText(h, exth::language, 1); !tag.empty()) return tag;
    static constexpr std::pair<uint32_t, std::string_view> known[]{
        {1, "ar"}, {4, "zh"}, {5, "cs"}, {6, "da"}, {7, "de"}, {8, "el"}, {9, "en"}, {10, "es"}, {11, "fi"},
        {12, "fr"}, {13, "he"}, {14, "hu"}, {16, "it"}, {17, "ja"}, {18, "ko"}, {19, "nl"}, {20, "no"}, {21, "pl"},
        {22, "pt"}, {25, "ru"}, {29, "sv"}, {31, "tr"}};
    for (const auto& [code, tag] : known)
        if (code == (h.locale & 0xFF)) return std::string(tag);
    return {};
}

// First bytes of a JPEG, PNG or GIF inside the start of a record (some files put a small wrapper in front).
std::optional<size_t> imageStart(std::string_view head) {
    static constexpr std::string_view marks[]{"\xff\xd8\xff"sv, "\x89PNG\r\n\x1a\n"sv, "GIF87a"sv, "GIF89a"sv};
    for (size_t i = 0; i < head.size(); ++i)
        for (const auto mark : marks)
            if (head.substr(i).starts_with(mark)) return i;
    return std::nullopt;
}

class CoverSearch {
public:
    CoverSearch(const IByteStream& stream, const Palm& palm) : stream_(stream), palm_(palm) {}
    wil::com_ptr<IWICBitmapSource> record(uint64_t index) {
        if (decodes_ >= maxDecodes || !tried_.insert(index).second) return nullptr;
        const auto span = palm_.range(index);
        if (!span || !span->size) return nullptr;
        auto head = stream_.read(span->begin, static_cast<size_t>(std::min<uint64_t>(span->size, 64)));
        if (!head) return nullptr;
        const auto start = imageStart(chars(*head));
        if (!start) return nullptr;
        ++decodes_;
        const uint64_t size = span->size - *start;
        if (size > maxEncodedImage) return nullptr;
        auto bytes = stream_.read(span->begin + *start, static_cast<size_t>(size));
        if (!bytes) return nullptr;
        auto picture = decodeImage(*bytes);
        return picture ? *picture : nullptr;
    }
    wil::com_ptr<IWICBitmapSource> first(std::span<const uint64_t> indices) {
        for (const auto index : indices)
            if (auto picture = record(index)) return picture;
        return nullptr;
    }
    wil::com_ptr<IWICBitmapSource> scan(uint64_t from) {
        for (uint64_t i = from; i < from + maxScan && i < palm_.offsets.size(); ++i)
            if (auto picture = record(i)) return picture;
        return nullptr;
    }
private:
    const IByteStream& stream_;
    const Palm& palm_;
    std::set<uint64_t> tried_;
    size_t decodes_{};
};

// The KF8 half of a combined MOBI/AZW file starts after a "BOUNDARY" record that EXTH 121 points at.
std::optional<std::pair<uint64_t, Header>> kf8Header(const IByteStream& stream, const Palm& palm, const Header& header) {
    const auto boundary = exthNumber(header, exth::kf8Boundary);
    if (!boundary || *boundary == absent) return std::nullopt;
    uint64_t start = *boundary;
    if (const auto mark = palm.read(stream, start, 16); mark && chars(*mark) == "BOUNDARY") ++start;
    const auto record = palm.read(stream, start, maxRecord0);
    if (!record) return std::nullopt;
    auto parsed = parseHeader(*record);
    if (!parsed.mobi) return std::nullopt;
    return std::pair{start, std::move(parsed)};
}
}

bool mobiProbe(Bytes prefix) {
    if (prefix.size() < 78) return false;
    const auto kind = chars(prefix).substr(60, 8);
    return (kind == "BOOKMOBI" || kind == "TEXtREAd") && be16(prefix, 76) >= 1;
}

Result<Card> readMobi(const Document& doc) {
    return guarded([&]() -> Result<Card> {
        const auto palm = openPalm(doc);
        if (!palm) return std::unexpected(palm.error());
        const auto record0 = palm->read(*doc.stream, 0, maxRecord0);
        if (!record0) return std::unexpected(record0.error());
        const Header header = parseHeader(*record0);

        std::string title = exthText(header, exth::updatedTitle, 1);
        if (title.empty()) title = utf8Of(header, header.fullName);
        if (trim(title).empty()) title = convertToUtf8(palm->name, 1252);
        const std::string author = exthText(header, exth::author);
        std::string identifier = exthText(header, exth::asin, 1);
        for (const auto type : {exth::asinAlt, exth::isbn})
            if (identifier.empty()) identifier = exthText(header, type, 1);
        const std::string published = exthText(header, exth::published, 1);
        const std::string format = !header.mobi ? "PalmDOC"
                                 : header.version >= 8 ? "KF8"
                                 : header.version ? "MOBI " + std::to_string(header.version) : "MOBI";

        wil::com_ptr<IWICBitmapSource> picture;
        if (header.mobi && !palm->palmdoc) {
            std::vector<uint64_t> covers, thumbnails;
            const auto collect = [&](const Header& h, uint64_t base) {
                if (h.firstImage == absent) return;
                if (const auto cover = exthNumber(h, exth::coverOffset)) covers.push_back(base + h.firstImage + *cover);
                if (const auto thumb = exthNumber(h, exth::thumbOffset)) thumbnails.push_back(base + h.firstImage + *thumb);
            };
            collect(header, 0);
            if (const auto kf8 = kf8Header(*doc.stream, *palm, header)) {
                collect(kf8->second, 0);
                collect(kf8->second, kf8->first);
            }
            CoverSearch search(*doc.stream, *palm);
            picture = search.first(covers);
            if (!picture) picture = search.first(thumbnails);
            if (!picture) picture = search.scan(header.firstImage != absent ? header.firstImage : 1ull + header.textRecords);
        }

        Card card;
        card.title = tidy(title, 160);
        card.heading = tr(doc, L"E-book");
        card.add(L"Author", author, 160);
        if (header.encryption) card.add(L"Note", tr(doc, L"DRM protected"));
        card.add(L"Publisher", exthText(header, exth::publisher), 120);
        if (!published.empty()) card.add(L"Published", dateText(published));
        card.add(L"Language", languageOf(header), 40);
        card.add(L"Format", format, 24);
        if (!header.mobi) card.add(L"Characters", whole(header.textLength));
        card.add(L"Identifier", identifier, 80);
        card.add(L"Subjects", exthText(header, exth::subject), 160);
        card.add(L"Description", plainText(exthText(header, exth::description, 1)), 300);
        card.picture = picture;
        card.addPictureSize(L"Cover");
        card.summary = summary(card.title, tidy(author, 120), tr(doc, L"E-book"));
        card.art = {Artwork::Kind::book, card.title.empty() ? iconLabel(doc.extension) : card.title, tidy(author, 80), 0, 0};
        return card;
    });
}
}
#endif
