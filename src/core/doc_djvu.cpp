#include "doc_books.h"

#if ENABLE_EBOOK
namespace eve::doc {
namespace {
constexpr size_t maxComponents = 4096, maxChunks = 64;

struct Page {
    uint32_t width{}, height{}, dpi{}, major{}, minor{};
};
struct Directory {
    bool bundled{};
    uint32_t files{};
    std::vector<uint32_t> offsets;
};

std::optional<Buffer> readAt(const IByteStream& stream, uint64_t offset, size_t size) {
    if (offset > stream.size() || size > stream.size() - offset) return std::nullopt;
    auto bytes = stream.read(offset, size);
    if (!bytes || bytes->size() != size) return std::nullopt;
    return std::move(*bytes);
}

// Walks the chunks of the FORM that starts at `form`, calling `visit(id, dataOffset, length)` until it returns true.
template<class Visit>
bool walkChunks(const IByteStream& stream, uint64_t form, Visit&& visit) {
    const auto head = readAt(stream, form, 12);
    if (!head) return false;
    const uint64_t end = std::min<uint64_t>(stream.size(), form + 8 + number(*head, 4, 4));
    uint64_t at = form + 12;
    for (size_t i = 0; i < maxChunks && at + 8 <= end; ++i) {
        const auto chunk = readAt(stream, at, 8);
        if (!chunk) return false;
        const uint64_t length = number(*chunk, 4, 4);
        if (visit(chars(*chunk).substr(0, 4), at + 8, length)) return true;
        at += 8 + length + (length & 1);
    }
    return false;
}

bool isPage(const IByteStream& stream, uint64_t form) {
    const auto head = readAt(stream, form, 12);
    return head && chars(*head).substr(0, 4) == "FORM" && chars(*head).substr(8, 4) == "DJVU";
}

std::optional<Page> pageAt(const IByteStream& stream, uint64_t form) {
    if (!isPage(stream, form)) return std::nullopt;
    std::optional<Page> page;
    walkChunks(stream, form, [&](std::string_view id, uint64_t at, uint64_t length) {
        if (id != "INFO") return false;
        const auto data = length >= 5 ? readAt(stream, at, static_cast<size_t>(std::min<uint64_t>(length, 10))) : std::nullopt;
        if (!data) return true;
        Page found;
        found.width = number(*data, 0, 2);
        found.height = number(*data, 2, 2);
        found.minor = octet(*data, 4);
        if (data->size() >= 6) found.major = octet(*data, 5);
        if (data->size() >= 8) found.dpi = number(*data, 6, 2, true);
        // The low three flag bits hold the rotation; a quarter turn swaps the sides.
        const unsigned rotation = data->size() >= 10 ? octet(*data, 9) & 7u : 0u;
        if (rotation == 5 || rotation == 6) std::swap(found.width, found.height);
        page = found;
        return true;
    });
    return page;
}

std::optional<Directory> directoryOf(const IByteStream& stream) {
    std::optional<Directory> directory;
    walkChunks(stream, 4, [&](std::string_view id, uint64_t at, uint64_t length) {
        if (id != "DIRM") return false;
        const auto data = length >= 3 ? readAt(stream, at, static_cast<size_t>(std::min<uint64_t>(length, 3 + 4 * maxComponents)))
                                      : std::nullopt;
        if (!data) return true;
        Directory found;
        found.bundled = (octet(*data, 0) & 0x80) != 0;
        found.files = number(*data, 1, 2);
        for (size_t i = 0; found.bundled && i < std::min<size_t>(found.files, maxComponents) && 3 + 4 * i + 4 <= data->size(); ++i)
            found.offsets.push_back(number(*data, 3 + 4 * i, 4));
        directory = std::move(found);
        return true;
    });
    return directory;
}

std::wstring inches(const Page& page, Language language) {
    return decimal(static_cast<double>(page.width) / page.dpi, 1, language) + L" \u00d7 " +
           decimal(static_cast<double>(page.height) / page.dpi, 1, language) + L"\u2033";
}
}

bool djvuProbe(Bytes prefix) {
    if (prefix.size() < 16) return false;
    const auto s = chars(prefix);
    return s.starts_with("AT&TFORM") && (s.substr(12, 4) == "DJVU" || s.substr(12, 4) == "DJVM");
}

Result<Card> readDjvu(const Document& doc) {
    return guarded([&]() -> Result<Card> {
        if (!djvuProbe(doc.data)) return fail("Content does not match extension");
        const IByteStream& stream = *doc.stream;
        const bool multi = chars(doc.data).substr(12, 4) == "DJVM";
        std::optional<Page> first;
        uint64_t pages = 1;
        bool indirect = false;
        if (!multi) {
            first = pageAt(stream, 4);
        } else {
            const auto directory = directoryOf(stream);
            if (!directory) return fail("Invalid or unsupported document");
            pages = directory->files;
            indirect = !directory->bundled;
            if (directory->bundled) {
                // Only the first page is parsed; the others are counted by their FORM type (shared components are no
                // pages). A directory with more entries than are examined keeps its declared number.
                const bool countAll = directory->files <= maxComponents;
                uint64_t found = 0;
                for (const auto offset : directory->offsets) {
                    if (first ? isPage(stream, offset) : (first = pageAt(stream, offset)).has_value()) ++found;
                    if (first && !countAll) break;
                }
                if (found && countAll) pages = found;
            }
        }
        if ((!multi && !first) || !pages || (first && (!first->width || !first->height)))
            return fail("Invalid or unsupported document");

        Card card;
        card.heading = tr(doc, L"DjVu document");
        const std::wstring pageCount = whole(pages) + (pages == 1 ? L" page" : L" pages");
        std::wstring size, caption;   // "2480 × 3508 px", and the lines drawn on the generated page
        if (first) {
            card.width = first->width;
            card.height = first->height;
            size = dimensions(first->width, first->height) + L" px";
            caption = size;
        }
        if (indirect) card.add(L"Files", whole(pages));
        else card.add(L"Pages", whole(pages));
        card.add(L"Page size", size);
        if (first && first->dpi >= 25 && first->dpi <= 1200) {
            const auto print = inches(*first, doc.language);
            card.add(L"Print size", print);
            card.add(L"Resolution", whole(first->dpi) + L" dpi");
            caption += L"\n" + whole(first->dpi) + L" dpi \u00b7 " + print;
        }
        if (first && (first->major || first->minor)) card.add(L"Version", whole(first->major) + L"." + whole(first->minor));
        if (indirect) card.add(L"Note", tr(doc, L"Index of a multi-file document"));
        else caption += (caption.empty() ? L"" : L"\n") + pageCount;
        card.summary = indirect ? card.heading : pageCount + (size.empty() ? L"" : L" \u00b7 " + size);
        card.art = {Artwork::Kind::scan, L"DjVu", caption, first ? first->width : 0, first ? first->height : 0};
        return card;
    });
}
}
#endif
