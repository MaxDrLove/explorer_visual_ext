#include "graphics.h"
#include "rich_box.h"
#include "rich_doc.h"
#include "rich_rtf.h"
#include "txt_doc.h"
#include <cstring>
#include <mutex>
#include <optional>

// RichDocumentHandler: .md .markdown .html .htm .rtf drawn as formatted, script-free documents.
//   parse (rich_html.cpp / rich_md.cpp / rich_rtf.cpp) -> normalise -> buildPage -> layoutPage -> paintPage (rich_build/layout/paint.cpp)
// The parsed tree and the last laid-out page live in Document::cache, so scrolling a preview only repaints.
namespace eve {
namespace {
using namespace rich;

template<class Body>
auto guarded(Body&& body) -> decltype(body()) try {
    return body();
} catch (const wil::ResultException& e) {
    return fail("Cannot draw the document", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory while drawing", E_OUTOFMEMORY);
} catch (const std::exception&) {
    return fail("Cannot draw the document", E_FAIL);
}

#ifdef NDEBUG
constexpr auto kBudget = 400ms;    // wall-clock budget of building and of laying out a page
#else
constexpr auto kBudget = 3000ms;
#endif
constexpr float kLane = 14;        // px (at 96 dpi) left free at the right edge for the shell's overlay scroll bar
constexpr size_t kCopyChars = 4 * MiB;   // the most text Ctrl+C puts on the clipboard

struct Summary {
    size_t headings{}, links{}, images{}, words{};
    std::wstring description, language;
};

struct Laid {
    Page page;
    float width{}, viewportHeight{}, scale{};
    bool dark{};
    std::wstring note;
    float noteHeight{};
    [[nodiscard]] float height() const noexcept { return page.height + noteHeight; }
};

struct Model {
    std::mutex mutex;
    Tree tree;
    ImageMap images;
    bool markdown{};
    std::optional<Summary> summary;
    std::shared_ptr<const Laid> laid;
};

[[nodiscard]] bool isSpace(wchar_t c) noexcept {
    return c == L' ' || (c >= L'\t' && c <= L'\r') || c == 0x00A0 || (c >= 0x2000 && c <= 0x200B) || c == 0x3000;
}

// The cut-off note: RTF files are read further than the other formats because pictures sit inside them.
[[nodiscard]] std::wstring_view truncationNote(const Document& doc) noexcept {
    return doc.extension == ".rtf" ? L"First 8 MiB shown" : L"First 2 MiB shown";
}

// An RTF document begins with "{\rtf"; the reader tolerates blanks and junk before it, within the first KiB.
[[nodiscard]] bool startsRtf(Bytes data) noexcept {
    const std::string_view head(reinterpret_cast<const char*>(data.data()), std::min<size_t>(data.size(), 1024));
    return head.contains("{\\rtf");
}

[[nodiscard]] bool isInline(std::string_view tag) noexcept {
    static constexpr std::string_view list[]{"a", "abbr", "b", "bdi", "bdo", "big", "cite", "code", "data", "del", "dfn", "em", "font",
                                             "i", "ins", "kbd", "label", "mark", "q", "s", "samp", "small", "span", "strike",
                                             "strong", "sub", "sup", "time", "tt", "u", "var"};
    return std::find(std::begin(list), std::end(list), tag) != std::end(list);
}

[[nodiscard]] bool isHidden(std::string_view tag) noexcept {
    return tag == "head" || tag == "script" || tag == "style" || tag == "template" || tag == "noscript" || tag == "title";
}

[[nodiscard]] std::wstring tidy(std::wstring_view text, size_t limit) {
    std::wstring out;
    bool space = false;
    for (const wchar_t c : text) {
        if (isSpace(c)) { space = !out.empty(); continue; }
        if (space) out += L' ';
        space = false;
        out += c;
        if (out.size() >= limit) { out += L'\u2026'; break; }
    }
    return out;
}

// Counts what the document shows without laying anything out.
Summary summarise(const Node& root) {
    Summary summary;
    bool inWord = false;
    struct Item {
        const Node* node;
        bool hidden;
    };
    std::vector<Item> stack{{&root, false}};
    while (!stack.empty()) {
        const Item item = stack.back();
        stack.pop_back();
        if (!item.node) { inWord = false; continue; }
        const Node& node = *item.node;
        if (node.isText()) {
            if (item.hidden) continue;
            for (const wchar_t c : node.text) {
                if (isSpace(c)) { inWord = false; continue; }
                if (!inWord) ++summary.words;
                inWord = true;
            }
            continue;
        }
        const std::string& tag = node.tag;
        if (tag.size() == 2 && tag[0] == 'h' && tag[1] >= '1' && tag[1] <= '6') ++summary.headings;
        else if (tag == "a" && node.attribute("href")) ++summary.links;
        else if (tag == "img") ++summary.images;
        else if (tag == "meta" && summary.description.empty()) {
            const auto* name = node.attribute("name");
            const auto* content = node.attribute("content");
            if (name && content && _wcsicmp(name->c_str(), L"description") == 0) summary.description = tidy(*content, 240);
        } else if (tag == "html" && summary.language.empty()) {
            if (const auto* lang = node.attribute("lang")) summary.language = tidy(*lang, 40);
        }
        const bool inline_ = isInline(tag);
        if (!inline_) {
            inWord = false;
            stack.push_back({nullptr, false});
        }
        const bool hidden = item.hidden || isHidden(tag);
        for (auto it = node.children.rbegin(); it != node.children.rend(); ++it)
            if (*it) stack.push_back({it->get(), hidden});
    }
    return summary;
}

// Markdown under its many extensions; the rest of this handler's files are HTML (or RTF).
bool isMarkdown(std::string_view extension) noexcept {
    static constexpr std::string_view names[]{".md", ".markdown", ".mdown", ".mkd", ".mkdn", ".mdwn", ".rmd", ".qmd"};
    return std::ranges::contains(names, extension);
}

std::shared_ptr<Model> makeModel(Tree tree, bool markdown) {
    auto model = std::make_shared<Model>();
    model->tree = std::move(tree);
    if (!model->tree.root) model->tree.root = makeElement("#document");
    model->markdown = markdown;
    normalise(*model->tree.root);
    return model;
}

Result<std::shared_ptr<Model>> modelOf(const Document& doc) {
    static std::mutex guard;
    std::scoped_lock lock(guard);
    if (doc.cache) return std::static_pointer_cast<Model>(doc.cache);
    Buffer whole;
    Bytes bytes(doc.data);
    // RTF files carry their pictures inline, so they may be read further than the text formats.
    const bool rtf = doc.extension == ".rtf";
    const size_t limit = rtf ? kMaxRtfInput : kMaxInput;
    bool tooLong = false;
    if (doc.stream) {
        const uint64_t size = doc.stream->size();
        tooLong = size > limit;
        const auto wanted = static_cast<size_t>(std::min<uint64_t>(size, limit));
        if (wanted > bytes.size()) {
            auto read = doc.stream->read(0, wanted);
            if (read) {
                whole = std::move(*read);
                bytes = whole;
            } else if (bytes.empty()) {
                return std::unexpected(read.error());
            }
        }
        bytes = bytes.first(std::min(bytes.size(), wanted));
    } else if (bytes.size() > limit) {
        tooLong = true;
        bytes = bytes.first(limit);
    }
    const bool markdown = isMarkdown(doc.extension);
    auto parsed = rtf ? parseRtf(bytes) : markdown ? parseMarkdown(bytes) : parseHtml(bytes);
    if (!parsed) return std::unexpected(parsed.error());
    parsed->truncated = parsed->truncated || tooLong;
    auto model = makeModel(std::move(*parsed), markdown);
    doc.cache = model;
    return model;
}

[[nodiscard]] bool isLight(Argb color) noexcept {
    const auto r = (color >> 16) & 0xFF, g = (color >> 8) & 0xFF, b = color & 0xFF;
    return r * 299 + g * 587 + b * 114 > 140 * 1000;
}

// In the dark theme a document that brings its own (light) paper keeps it, and one that styles itself without naming a
// background is shown on white, where its dark text stays readable.
[[nodiscard]] bool wantsLightPaper(const Page& page) noexcept {
    return page.authorCanvas ? isLight(page.canvas) : page.authorStyled;
}

// Builds and lays out the page for `width` px (model.mutex held); the last result is kept.
std::shared_ptr<const Laid> laidOut(Model& model, const Document& doc, float width, float viewportHeight, float scale, bool dark) {
    if (const auto& last = model.laid; last && last->width == width && last->viewportHeight == viewportHeight && last->scale == scale &&
                                       last->dark == dark)
        return last;
    auto laid = std::make_shared<Laid>();
    laid->width = width;
    laid->viewportHeight = viewportHeight;
    laid->scale = scale;
    laid->dark = dark;
    BuildParams params;
    params.scale = scale;
    params.width = width;
    params.viewportHeight = viewportHeight;
    params.dark = dark;
    params.markdown = model.markdown;
    params.language = &doc.language;
    const auto budget = [] { return Deadline{std::chrono::steady_clock::now() + kBudget}; };
    params.deadline = budget();
    laid->page = buildPage(*model.tree.root, model.images, params);
    if (dark && wantsLightPaper(laid->page)) {
        params.dark = false;
        params.deadline = budget();
        laid->page = buildPage(*model.tree.root, model.images, params);
    }
    layoutPage(laid->page, width, budget());
    std::wstring note;
    const auto append = [&](std::wstring_view text) {
        if (!note.empty()) note += L"  |  ";
        note += text;
    };
    if (model.tree.truncated) append(doc.language.text(truncationNote(doc)));
    if (laid->page.cut) append(doc.language.text(L"Content cut"));
    laid->note = std::move(note);
    if (!laid->note.empty()) laid->noteHeight = std::round(40.f * scale);
    model.laid = laid;
    return laid;
}

// The faint line at the end of a page that was cut short.
void drawNote(ID2D1RenderTarget* target, const Laid& laid, float scrollY, float viewHeight) {
    if (laid.note.empty()) return;
    const float top = laid.page.height;
    if (top - scrollY >= viewHeight || top + laid.noteHeight - scrollY <= 0) return;
    const float scale = laid.scale;
    const Argb ink = laid.page.dark ? 0xFF8B949E : 0xFF6E7781;
    text::Ifc ifc;
    ifc.text = laid.note;
    ifc.family = intern(L"Segoe UI");
    ifc.size = 12.f * scale;
    ifc.align = TextAlign::center;
    ifc.runs.push_back({.start = 0, .length = static_cast<uint32_t>(ifc.text.size()), .family = ifc.family, .size = ifc.size, .color = ink});
    const float margin = std::round(16.f * scale);
    const auto shaped = text::shape(ifc, std::max(1.f, laid.page.width - 2 * margin));
    text::Brushes brushes(target);
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target->SetTransform(D2D1::Matrix3x2F::Translation(0, -scrollY));
    const float line = std::max(1.f, std::round(scale));
    target->FillRectangle(D2D1::RectF(margin, top + std::round(8.f * scale), laid.page.width - margin, top + std::round(8.f * scale) + line),
                          brushes.get((ink & 0x00FFFFFF) | 0x40000000));
    text::draw(brushes, ifc, shaped.layout.get(), margin, top + std::round(16.f * scale));
    target->SetTransform(D2D1::Matrix3x2F::Identity());
}

struct Geometry {
    UINT width{}, height{};    // the bitmap
    float scale{1};
    float layoutWidth{};       // the page; the rest is the scroll bar's lane
};

// The lane continues whatever is flat at the page's right edge (a full-width header, for instance); elsewhere it keeps the
// page colour.
void extendEdge(Bitmap& bitmap, UINT from) noexcept {
    if (!bitmap.bits || from < 2 || from >= bitmap.width) return;
    const size_t stride = static_cast<size_t>(bitmap.width) * 4;
    for (UINT y = 0; y < bitmap.height; ++y) {
        BYTE* row = bitmap.bits + y * stride;
        const BYTE* edge = row + static_cast<size_t>(from - 1) * 4;
        if (std::memcmp(edge, edge - 4, 4) != 0) continue;
        for (UINT x = from; x < bitmap.width; ++x) std::memcpy(row + static_cast<size_t>(x) * 4, edge, 4);
    }
}

[[nodiscard]] Geometry paneGeometry(const Document& doc, UINT side) noexcept {
    const Viewport size = pageSize(doc, side);
    const bool known = doc.view.width && doc.view.height;
    const float scale = known ? std::clamp(static_cast<float>(doc.view.dpi ? doc.view.dpi : 96) / 96.f, .75f, 4.f) : 1.f;
    return {size.width, size.height, scale, std::max(96.f, static_cast<float>(size.width) - std::round(kLane * scale))};
}

Result<PreviewPage> previewPage(const Document& doc, UINT side, size_t first) {
    auto model = modelOf(doc);
    if (!model) return std::unexpected(model.error());
    Model& m = **model;
    std::scoped_lock lock(m.mutex);
    const Geometry g = paneGeometry(doc, side);
    const auto laid = laidOut(m, doc, g.layoutWidth, static_cast<float>(g.height), g.scale, !lightTheme());
    const float viewWidth = static_cast<float>(g.width), viewHeight = static_cast<float>(g.height);

    // One scroll row is about one line of body text.
    const float row = std::max(1.f, std::round(13.f * g.scale * 1.5f));
    const float documentHeight = laid->height();
    const auto visible = std::max<size_t>(1, static_cast<size_t>(viewHeight / row));
    size_t total = 0;
    if (documentHeight > viewHeight) total = std::max(static_cast<size_t>(std::ceil(documentHeight / row)), visible + 1);
    first = total > visible ? std::min(first, total - visible) : 0;
    const float offset = total ? std::min(static_cast<float>(first) * row, std::max(0.f, documentHeight - viewHeight)) : 0.f;

    Canvas canvas(g.width, g.height);
    canvas.fill(D2D1::RectF(0, 0, viewWidth, viewHeight), laid->page.canvas & 0x00FFFFFF);
    std::vector<PreviewLink> links;
    paintPage(laid->page, canvas.target.get(), offset, viewWidth, viewHeight, &links);
    drawNote(canvas.target.get(), *laid, offset, viewHeight);
    Bitmap bitmap = canvas.finish();
    extendEdge(bitmap, static_cast<UINT>(std::lround(g.layoutWidth)));
    return PreviewPage{.bitmap = std::move(bitmap), .first = first, .visible = visible, .total = total, .links = std::move(links)};
}

// The top of the page on a square sheet about 2.5 times the thumbnail's side, scaled down.
Result<Bitmap> thumbnail(const Document& doc, UINT side) {
    auto model = modelOf(doc);
    if (!model) return std::unexpected(model.error());
    Model& m = **model;
    std::scoped_lock lock(m.mutex);
    const UINT paper = std::clamp<UINT>(static_cast<UINT>(std::lround(static_cast<float>(side) * 2.5f)), 160, maxSide);
    const float sheet = static_cast<float>(paper);
    const auto laid = laidOut(m, doc, sheet, sheet, 1.f, !lightTheme());
    Canvas canvas(paper, paper);
    canvas.fill(D2D1::RectF(0, 0, sheet, sheet), laid->page.canvas & 0x00FFFFFF);
    paintPage(laid->page, canvas.target.get(), 0, sheet, sheet);
    drawNote(canvas.target.get(), *laid, 0, sheet);
    const Bitmap full = canvas.finish();
    wil::com_ptr<IWICBitmap> source;
    THROW_IF_FAILED(imaging()->CreateBitmapFromMemory(full.width, full.height, GUID_WICPixelFormat32bppPBGRA, full.width * 4,
                                                      full.width * full.height * 4, full.bits, source.put()));
    auto bitmap = scale(source.get(), side);
    stampBadge(bitmap, doc);
    return bitmap;
}

[[nodiscard]] std::wstring counted(const Language& language, size_t n, std::wstring_view one, std::wstring_view many) {
    return std::format(L"{} {}", n, language.text(n == 1 ? one : many));
}

Result<Properties> properties(const Document& doc) {
    auto model = modelOf(doc);
    if (!model) return std::unexpected(model.error());
    Model& m = **model;
    std::scoped_lock lock(m.mutex);
    if (!m.summary) m.summary = summarise(*m.tree.root);
    const Summary& s = *m.summary;
    const auto& lang = doc.language;
    const std::wstring title = tidy(m.tree.title, 200);

    std::wstring comment = title;
    const auto part = [&](size_t n, std::wstring_view one, std::wstring_view many) {
        if (!comment.empty()) comment += L" | ";
        comment += counted(lang, n, one, many);
    };
    if (s.headings) part(s.headings, L"heading", L"headings");
    if (s.links) part(s.links, L"link", L"links");
    if (s.images) part(s.images, L"image", L"images");
    part(s.words, L"word", L"words");

    Properties p;
    p.comment = std::move(comment);
    const auto put = [&](std::wstring_view key, std::wstring value) {
        p.details.emplace_back(std::wstring(lang.text(key)), std::move(value));
    };
    if (!title.empty()) put(L"Title", title);
    put(L"Headings", std::to_wstring(s.headings));
    put(L"Links", std::to_wstring(s.links));
    put(L"Images", std::to_wstring(s.images));
    put(L"Words", std::to_wstring(s.words));
    if (!s.description.empty()) put(L"Description", s.description);
    if (!s.language.empty()) put(L"Language", s.language);
    if (m.tree.truncated) {
        const std::wstring note(lang.text(truncationNote(doc)));
        p.comment += L" | " + note;
        put(L"Note", note);
    }
    return p;
}

class RichDocumentHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "RichDocumentHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override {
        static constexpr std::string_view list[]{".md", ".markdown", ".mdown", ".mkd", ".mkdn", ".mdwn", ".rmd", ".qmd", ".html",
                                                 ".htm", ".xhtml", ".xht", ".rtf"};
        return list;
    }
    bool probe(std::string_view extension, Bytes data) const override {
        if (extension == ".rtf") return startsRtf(data);
        return txt::acceptable(extension, data);
    }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        return guarded([&] { return thumbnail(doc, side); });
    }
    Result<PreviewPage> render_preview_page(const Document& doc, UINT side, size_t first) const override {
        return guarded([&] { return previewPage(doc, side, first); });
    }
    Result<Properties> read_properties(const Document& doc) const override {
        return guarded([&] { return properties(doc); });
    }
    Result<std::wstring> extract_text(const Document& doc) const override {
        return guarded([&]() -> Result<std::wstring> {
            auto model = modelOf(doc);
            if (!model) return std::unexpected(model.error());
            Model& m = **model;
            std::scoped_lock lock(m.mutex);
            if (m.tree.truncated) return fail("Only the start of this document is shown", HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE));
            bool cut = false;
            auto text = plainText(*m.tree.root, kCopyChars, cut);
            if (cut) return fail("This document has too much text to copy", HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE));
            return text;
        });
    }
};
}
const IFormatHandler& richDocument() { static RichDocumentHandler h; return h; }
std::shared_ptr<void> rich::documentCache(Tree tree, bool markdown) { return makeModel(std::move(tree), markdown); }
}
