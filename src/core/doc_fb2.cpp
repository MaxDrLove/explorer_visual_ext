#include "doc_books.h"

#if ENABLE_EBOOK
namespace eve::doc {
namespace {
constexpr uint64_t maxFile = 64 * MiB;
constexpr size_t chunk = 4 * MiB, overlap = 1024, maxHead = 4 * MiB, maxPayload = 24 * MiB, readAhead = MiB, maxBinaries = 20000;

Bytes bytesOf(const std::string& s) {
    return {reinterpret_cast<const std::byte*>(s.data()), s.size()};
}

struct Binary {
    uint64_t payload{};   // offset of the first character after the opening tag
    std::string id, type;
};

// Calls `visit` for every non-empty <binary> element in file order until it returns true. Binaries follow the text, so
// the file is read in large chunks that overlap by more than the longest tag accepted.
template<class Visit>
void scanBinaries(const IByteStream& stream, uint64_t total, Visit&& visit) {
    size_t seen = 0;
    for (uint64_t base = 0; base < total; base += chunk) {
        const auto want = static_cast<size_t>(std::min<uint64_t>(chunk + overlap, total - base));
        auto bytes = stream.read(base, want);
        if (!bytes) return;
        const auto text = chars(*bytes);
        const bool last = base + want >= total;
        const size_t limit = last ? text.size() : chunk;
        for (auto at = text.find("<binary"); at != text.npos && at < limit; at = text.find("<binary", at + 7)) {
            if (++seen > maxBinaries) return;
            const auto after = at + 7;
            if (after >= text.size() || (text[after] != ' ' && text[after] != '\t' && text[after] != '\r' && text[after] != '\n'))
                continue;
            const auto window = text.substr(after, overlap - 8);
            const auto found = window.find('>');
            if (found == window.npos || window[found - 1] == '/') continue;
            const auto close = after + found;
            const auto tag = parseXml(std::string(text.substr(at, close - at + 1)) + "</binary>");
            if (tag.children.empty()) continue;
            Binary binary{base + close + 1, std::string(tag.children[0].attr("id")),
                          std::string(tag.children[0].attr("content-type"))};
            if (visit(binary)) return;
        }
        if (last) return;
    }
}

std::optional<std::string> payloadAt(const IByteStream& stream, uint64_t total, uint64_t start) {
    std::string payload;
    for (uint64_t at = start; at < total && payload.size() <= maxPayload;) {
        const auto want = static_cast<size_t>(std::min<uint64_t>(readAhead, total - at));
        auto bytes = stream.read(at, want);
        if (!bytes) return std::nullopt;
        const auto text = chars(*bytes);
        if (const auto end = text.find('<'); end != text.npos) {
            payload.append(text.substr(0, end));
            return payload;
        }
        payload.append(text);
        at += want;
    }
    return std::nullopt;
}

// The declared cover, or the first picture when the file names a cover that is not in it.
wil::com_ptr<IWICBitmapSource> coverOf(const IByteStream& stream, uint64_t total, std::string_view id) {
    std::optional<Binary> wanted, firstImage;
    scanBinaries(stream, total, [&](const Binary& binary) {
        if (!id.empty() && binary.id == id) {
            wanted = binary;
            return true;
        }
        if (!firstImage && istarts(binary.type, "image/")) firstImage = binary;
        return false;
    });
    const auto chosen = wanted ? wanted : firstImage;
    if (!chosen) return nullptr;
    const auto text = payloadAt(stream, total, chosen->payload);
    if (!text) return nullptr;
    auto decoded = base64Decode(*text, maxEncodedImage);
    if (!decoded) return nullptr;
    auto picture = decodeImage(*decoded);
    return picture ? *picture : nullptr;
}

std::string personName(const Node& person) {
    std::string name;
    for (const char* part : {"first-name", "middle-name", "last-name"}) {
        const Node* node = person.child(part);
        const auto text = node ? node->content() : std::string();
        if (!text.empty()) name += (name.empty() ? "" : " ") + text;
    }
    if (name.empty())
        if (const Node* nick = person.child("nickname")) name = nick->content();
    return name;
}
std::string people(const Node& info, std::string_view role) {
    std::string names;
    size_t shown = 0;
    for (const Node* person : info.all(role, 64)) {
        const auto name = personName(*person);
        if (name.empty()) continue;
        if (++shown > 6) {
            names += ", \xe2\x80\xa6";
            break;
        }
        names += (names.empty() ? "" : ", ") + name;
    }
    return names;
}
std::string textOf(const Node* parent, std::string_view name) {
    if (!parent) return {};
    const Node* node = parent->child(name);
    return node ? node->content() : std::string();
}
}

bool fb2Probe(Bytes prefix) {
    auto s = chars(prefix);
    if (s.starts_with("\xef\xbb\xbf")) s.remove_prefix(3);
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.remove_prefix(1);
    return (s.starts_with("<?xml") || s.starts_with("<FictionBook")) && s.find("FictionBook") != s.npos;
}

Result<Card> readFb2(const Document& doc) {
    return guarded([&]() -> Result<Card> {
        const uint64_t total = doc.stream->size();
        if (total > maxFile) return fail("Format size limit exceeded", E_INVALIDARG);
        std::string head(chars(doc.data));
        auto end = head.find("</description>");
        if (end == head.npos && total > head.size()) {
            auto more = doc.stream->read(0, static_cast<size_t>(std::min<uint64_t>(total, maxHead)));
            if (!more) return std::unexpected(more.error());
            head.assign(chars(*more));
            end = head.find("</description>");
        }
        if (end == head.npos) return fail("Content does not match extension");
        head.resize(end + 14);
        const auto dom = parseXml(utf8Text(bytesOf(head)));
        const Node* info = dom.find("title-info");
        if (!info) return fail("Content does not match extension");

        const std::string title = textOf(info, "book-title"), author = people(*info, "author");
        std::string genres;
        for (const Node* genre : info->all("genre", 8))
            if (const auto text = genre->content(); !text.empty()) genres += (genres.empty() ? "" : ", ") + text;
        std::string series;
        if (const Node* sequence = info->child("sequence"); sequence && !sequence->attr("name").empty()) {
            series = std::string(sequence->attr("name"));
            if (!sequence->attr("number").empty()) series += " #" + std::string(trim(sequence->attr("number")).substr(0, 12));
        }
        std::string date = textOf(info, "date");
        if (const Node* node = info->child("date"); node && !node->attr("value").empty()) date = std::string(node->attr("value"));
        std::string coverId;
        if (const Node* cover = info->child("coverpage")) {
            if (const Node* image = cover->find("image")) coverId = std::string(image->attr("href"));
            if (coverId.starts_with('#')) coverId.erase(0, 1);
        }
        const Node* publish = dom.find("publish-info");
        std::string year = textOf(publish, "year");

        Card card;
        card.title = tidy(title, 160);
        card.heading = tr(doc, L"E-book");
        card.add(L"Author", author, 160);
        card.add(L"Series", series, 120);
        card.add(L"Translator", people(*info, "translator"), 120);
        card.add(L"Genre", genres, 120);
        card.add(L"Language", textOf(info, "lang"), 40);
        if (!date.empty()) card.add(L"Published", dateText(date));
        else if (!year.empty()) card.add(L"Published", dateText(year));
        card.add(L"Publisher", textOf(publish, "publisher"), 120);
        card.add(L"Format", "FB2", 8);
        card.add(L"Identifier", textOf(publish, "isbn"), 40);
        card.add(L"Keywords", textOf(info, "keywords"), 160);
        card.add(L"Description", textOf(info, "annotation"), 300);
        if (!coverId.empty()) card.picture = coverOf(*doc.stream, total, coverId);
        card.addPictureSize(L"Cover");
        card.summary = summary(card.title, tidy(author, 120), tr(doc, L"E-book"));
        card.art = {Artwork::Kind::book, card.title.empty() ? iconLabel(doc.extension) : card.title, tidy(author, 80), 0, 0};
        return card;
    });
}
}
#endif
