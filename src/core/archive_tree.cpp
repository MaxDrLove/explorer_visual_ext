#include "archive_tree.h"
#include "tools.h"
#include "typesetter.h"

namespace eve::archive {
namespace {
// Declared sizes come from untrusted headers: totals stick at the maximum instead of wrapping around.
uint64_t saturatingAdd(uint64_t a, uint64_t b) noexcept { return b > UINT64_MAX - a ? UINT64_MAX : a + b; }
bool before(const Node* a, const Node* b) {
    if (a->folder != b->folder) return a->folder;
    // Explorer order ("file2" before "file10"); the ordinal tie-break keeps the order stable between renders.
    if (naturalLess(a->name, b->name)) return true;
    return !naturalLess(b->name, a->name) && a->name < b->name;
}
void flattenAll(const Node& directory, size_t depth, std::vector<Row>& rows) {
    std::vector<const Node*> kids;
    kids.reserve(directory.kids.size());
    for (const auto& entry : directory.kids) kids.push_back(entry.second.get());
    std::ranges::sort(kids, before);
    for (const auto* kid : kids) {
        rows.push_back({kid, depth});
        if (kid->folder) flattenAll(*kid, depth + 1, rows);
    }
}
// A release archive usually wraps everything in one folder; skip that wrapper on thumbnails.
const Node& unwrapped(const Node& root) {
    const Node* node = &root;
    for (int i = 0; i < 8 && node->kids.size() == 1 && node->kids.begin()->second->folder; ++i)
        node = node->kids.begin()->second.get();
    return *node;
}
void glyph(Canvas& canvas, bool folder, float x, float y, float size) {
    if (folder) {
        canvas.fill({x, y + size * .12f, x + size * .46f, y + size * .32f}, 0xd9a02c);
        canvas.fill({x, y + size * .26f, x + size, y + size * .86f}, 0xe8b64a);
    } else {
        canvas.fill({x + size * .14f, y + size * .04f, x + size * .84f, y + size * .94f}, 0x8aa4c8);
        canvas.fill({x + size * .28f, y + size * .32f, x + size * .70f, y + size * .40f}, 0xe5edf8);
        canvas.fill({x + size * .28f, y + size * .52f, x + size * .70f, y + size * .60f}, 0xe5edf8);
    }
}

Result<Bitmap> draw(const Document& doc, const Listing& listing, UINT side, bool preview, size_t& first,
                    size_t& visible, size_t& total) try {
    const auto language = doc.language;
    Canvas canvas(side);
    const bool light = lightTheme();
    const auto edge = static_cast<float>(side);
    const float font = preview ? std::clamp(edge / 38, 10.f, 19.f) : std::max(5.f, edge / 15);
    const float step = font * 1.42f, margin = font * .45f, indent = font * 1.25f;
    const float head = step * 1.3f, bottom = preview ? edge : edge - step;
    Typesetter print(canvas, font, light, language);
    canvas.fill({0, 0, edge, edge}, light ? 0xf7f9fc : 0x151d29);
    canvas.fill({0, 0, edge, head}, light ? 0xdceaff : 0x273956);
    glyph(canvas, true, margin, (head - font) / 2, font);
    print.draw(summary(listing, language), margin + font * 1.5f, (head - step) / 2,
               edge - margin * 2 - font * 1.5f, step, Typesetter::plain, {}, false, true);

    float top = head + margin;
    if (preview && !listing.note.empty()) {
        print.draw(listing.note, margin, top, edge - margin * 2, step, Typesetter::faint, {}, false, true);
        top += step;
    }
    const auto lines = static_cast<size_t>(std::max(1.f, std::floor((bottom - top) / step)));
    std::vector<Row> local;
    const std::vector<Row>* rows = &local;
    if (preview) {
        if (!listing.ordered) {
            listing.rows.clear();
            flattenAll(listing.root, 0, listing.rows);
            listing.ordered = true;
        }
        rows = &listing.rows;
        total = rows->size();
    } else {
        const Node& view = unwrapped(listing.root);
        std::vector<const Node*> kids;
        kids.reserve(view.kids.size());
        for (const auto& entry : view.kids) kids.push_back(entry.second.get());
        total = kids.size();
        const auto take = std::min(lines, kids.size());
        std::ranges::partial_sort(kids, kids.begin() + static_cast<ptrdiff_t>(take), before);
        for (size_t i = 0; i < take; ++i) local.push_back({kids[i], 0});
    }
    // When not everything fits, the last line is kept for the "more items" hint.
    const size_t capacity = total > lines && lines > 1 ? lines - 1 : lines;
    const size_t base = preview ? std::min(first, total > capacity ? total - capacity : 0) : 0;
    first = base;
    const size_t count = std::min(capacity, total - base);
    visible = count;
    const size_t hidden = total - base - count;

    const UINT rule = light ? 0xc5d2e1 : 0x3b4d62;
    const float sizeWidth = preview ? font * 8 : 0;
    float y = top;
    for (size_t i = 0; i < count; ++i) {
        const auto& [node, depth] = (*rows)[preview ? base + i : i];
        const float x = margin + static_cast<float>(depth) * indent;
        for (size_t d = 0; d < depth; ++d) {
            const float line = margin + static_cast<float>(d) * indent + font * .45f;
            canvas.fill({line, y, line + 1, y + step}, rule);
        }
        glyph(canvas, node->folder, x, y + (step - font) / 2, font);
        const float textX = x + font * 1.45f;
        print.draw(node->folder ? node->name + L'/' : node->name, textX, y,
                   edge - textX - margin - sizeWidth, step,
                   node->folder ? Typesetter::keyword : Typesetter::plain, {}, false, true);
        if (preview) print.draw(sizeText(node->size, language), edge - margin - sizeWidth, y, sizeWidth,
                                step, Typesetter::faint, {}, true);
        y += step;
    }
    if (total == 0) {
        // A note says why nothing is listed (for example encrypted file names); only a really empty archive says so.
        if (listing.note.empty())
            print.draw(language.text(L"Empty archive"), margin, top, edge - margin * 2, step, Typesetter::faint);
        else if (!preview)
            print.draw(listing.note, margin, top, edge - margin * 2, step, Typesetter::faint);
    } else if (hidden) {
        print.draw(std::format(L"… {} {}", hidden, language.text(L"more items")), margin, y,
                   edge - margin * 2, step, Typesetter::faint);
    }
    if (!preview) print.extension_badge(doc.extension, edge, bottom, font, step, margin);
    return canvas.finish();
} catch (const wil::ResultException& e) {
    return fail("Cannot draw the archive listing", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
}
}

std::wstring decodeName(std::string_view raw, UINT legacyCodePage) {
    if (raw.empty()) return {};
    const auto n = static_cast<int>(std::min<size_t>(raw.size(), 32768));
    UINT page = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    int length = MultiByteToWideChar(page, flags, raw.data(), n, nullptr, 0);
    if (!length) {
        page = legacyCodePage;
        flags = 0;
        length = MultiByteToWideChar(page, flags, raw.data(), n, nullptr, 0);
    }
    if (!length) return L"?";
    std::wstring out(static_cast<size_t>(length), L'\0');
    if (!MultiByteToWideChar(page, flags, raw.data(), n, out.data(), length)) return L"?";
    // Controls and bidirectional overrides could disguise a name in the listing.
    for (auto& c : out)
        if (c < 0x20 || c == 0x7f || c == 0x061c || c == 0x200e || c == 0x200f ||
            (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069))
            c = L'?';
    return out;
}

bool add(Listing& listing, std::wstring_view path, bool directory, uint64_t size, bool encrypted) {
    std::vector<std::wstring> parts;
    size_t start = 0;
    for (size_t i = 0; i <= path.size(); ++i) {
        if (i < path.size() && path[i] != L'/' && path[i] != L'\\') continue;
        const auto part = path.substr(start, i - start);
        start = i + 1;
        if (part.empty() || part == L".") continue;
        if (parts.size() == maxDepth) parts.back() += L'/' + std::wstring(part);
        else parts.emplace_back(part);
    }
    if (parts.empty()) return true;
    Node* current = &listing.root;
    for (size_t i = 0; i < parts.size(); ++i) {
        const bool folder = i + 1 < parts.size() || directory;
        auto& slot = current->kids[parts[i]];
        if (!slot) {
            if (++listing.nodes > maxNodes) return false;
            slot = std::make_unique<Node>();
            slot->name = parts[i];
            slot->folder = folder;
            listing.folders += folder;
        } else if (folder && !slot->folder) {
            slot->folder = true;
            ++listing.folders;
        }
        if (!directory) slot->size = saturatingAdd(slot->size, size);
        current = slot.get();
    }
    if (!directory) {
        ++listing.files;
        listing.bytes = saturatingAdd(listing.bytes, size);
        if (encrypted) ++listing.encrypted;
    }
    return true;
}

std::wstring summary(const Listing& listing, Language language) {
    auto text = std::format(L"{} {} | {} {} | {}", listing.files,
        language.text(listing.files == 1 ? L"file" : L"files"), listing.folders,
        language.text(listing.folders == 1 ? L"folder" : L"folders"), sizeText(listing.bytes, language));
    if (listing.encrypted)
        text += std::format(L" | {} {}", listing.encrypted,
            language.text(listing.encrypted == 1 ? L"encrypted entry" : L"encrypted entries"));
    return text;
}
Properties properties(const Document& doc, const Listing& listing) {
    Properties p{.comment = summary(listing, doc.language), .files = listing.files,
                 .folders = listing.folders, .bytes = listing.bytes};
    if (!listing.format.empty()) p.details.emplace_back(L"Format", listing.format);
    if (!listing.note.empty()) p.details.emplace_back(std::wstring(doc.language.text(L"Note")), listing.note);
    return p;
}
Result<Bitmap> renderThumbnail(const Document& doc, const Listing& listing, UINT side) {
    size_t first{}, visible{}, total{};
    return draw(doc, listing, side, false, first, visible, total);
}
Result<PreviewPage> renderPage(const Document& doc, const Listing& listing, UINT side, size_t first) {
    size_t visible{}, total{};
    auto bitmap = draw(doc, listing, side, true, first, visible, total);
    if (!bitmap) return std::unexpected(bitmap.error());
    return PreviewPage{std::move(*bitmap), first, visible, total > visible ? total : 0};
}
}
