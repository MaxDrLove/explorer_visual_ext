#include "doc_common.h"
#include "dom_builder.h"
#include "groups.h"
#include "rich_doc.h"
#include "tools.h"
#include <nlohmann/json.hpp>

// Google Drive for desktop leaves a small JSON file for every Docs, Sheets, Slides, ... document. The document itself lives
// online: all a file holds is its address, the account and the document id. The preview shows those and, for an address
// on a Google domain, a link that opens it in the browser.
namespace eve {
namespace {
constexpr uint64_t kMaxPointer = 64 * 1024;

struct Kind {
    std::wstring_view extension, application, noun;
    doc::Artwork::Kind art;
};
constexpr Kind kKinds[]{
    {L".gdoc", L"Google Docs", L"document", doc::Artwork::Kind::text},
    {L".gsheet", L"Google Sheets", L"spreadsheet", doc::Artwork::Kind::sheet},
    {L".gslides", L"Google Slides", L"presentation", doc::Artwork::Kind::slides},
    {L".gdraw", L"Google Drawings", L"drawing", doc::Artwork::Kind::drawing},
    {L".gform", L"Google Forms", L"form", doc::Artwork::Kind::text},
    {L".gsite", L"Google Sites", L"site", doc::Artwork::Kind::text},
    {L".gmap", L"Google My Maps", L"map", doc::Artwork::Kind::drawing},
    {L".gjam", L"Jamboard", L"jam", doc::Artwork::Kind::drawing},
    {L".gscript", L"Google Apps Script", L"script", doc::Artwork::Kind::text},
    {L".gtable", L"Google Tables", L"table", doc::Artwork::Kind::sheet},
};

const Kind& kindOf(std::string_view extension) {
    const auto wide = widen(extension);
    for (const auto& kind : kKinds)
        if (kind.extension == wide) return kind;
    return kKinds[0];
}

struct Pointer {
    std::string url, id, email, resource;
    bool openable{};   // an https address on a Google domain
};

bool googleAddress(std::string_view url) noexcept {
    constexpr std::string_view scheme = "https://";
    if (!url.starts_with(scheme)) return false;
    const auto host = url.substr(scheme.size(), url.find_first_of("/?#", scheme.size()) - scheme.size());
    if (host.find('@') != host.npos || host.find(':') != host.npos) return false;
    return host == "google.com" || host.ends_with(".google.com");
}

Result<Pointer> parse(Bytes data) try {
    const auto json = nlohmann::json::parse(chars(data), nullptr, false);
    if (!json.is_object()) return fail("Not a Google Drive shortcut", WINCODEC_ERR_BADIMAGE);
    Pointer pointer;
    const auto read = [&](const char* key, std::string& into) {
        const auto found = json.find(key);
        if (found != json.end() && found->is_string()) into = found->get<std::string>().substr(0, 2048);
    };
    read("url", pointer.url);
    read("doc_id", pointer.id);
    read("email", pointer.email);
    read("resource_id", pointer.resource);
    if (pointer.url.empty() && pointer.id.empty() && pointer.resource.empty())
        return fail("Not a Google Drive shortcut", WINCODEC_ERR_BADIMAGE);
    pointer.openable = isOpenableLink(widen(pointer.url)) && googleAddress(pointer.url);
    return pointer;
} catch (const std::exception&) {
    return fail("Not a Google Drive shortcut", WINCODEC_ERR_BADIMAGE);
}

Result<std::shared_ptr<const Pointer>> pointerOf(const Document& doc) {
    if (doc.content) return std::static_pointer_cast<const Pointer>(doc.content);
    auto parsed = parse(doc.data);
    if (!parsed) return std::unexpected(parsed.error());
    auto shared = std::make_shared<Pointer>(std::move(*parsed));
    doc.content = shared;
    return shared;
}

doc::Card cardOf(const Document& doc, const Pointer& pointer) {
    const auto& kind = kindOf(doc.extension);
    doc::Card card;
    card.heading = std::wstring(doc.language.text(kind.application));
    card.title = {};
    card.summary = std::format(L"{} | {}", kind.application, doc.language.text(kind.noun));
    card.art = {.kind = kind.art, .title = std::wstring(kind.application)};
    card.add(L"Application", std::wstring(kind.application));
    card.add(L"Account", pointer.email);
    card.add(L"Document ID", pointer.id);
    return card;
}

// The preview is a small rich document, so the address is a real link.
rich::Tree pageOf(const Document& doc, const Pointer& pointer) {
    using rich::DomBuilder;
    const auto& kind = kindOf(doc.extension);
    const auto& language = doc.language;
    DomBuilder page;
    const std::wstring heading = std::format(L"{} — {}", kind.application, language.text(kind.noun));
    page.element("h1", heading);
    page.element("p", language.text(L"A shortcut to a document stored online. Google Drive keeps only its address here."));
    page.open("table", {DomBuilder::attribute("cellpadding", L"6")});
    const auto row = [&](std::wstring_view label, const std::string& value, bool link) {
        if (value.empty()) return;
        page.open("tr");
        page.element("th", language.text(label), {DomBuilder::attribute("align", L"left")});
        page.open("td");
        if (link) {
            page.element("a", widen(value), {DomBuilder::attribute("href", widen(value))});
        } else {
            page.text(widen(value));
        }
        page.close();
        page.close();
    };
    row(L"Application", narrow(std::wstring(kind.application)), false);
    row(L"Account", pointer.email, false);
    row(L"Document ID", pointer.id, false);
    row(L"Resource", pointer.resource, false);
    row(L"Address", pointer.url, pointer.openable);
    page.close();
    if (pointer.openable) {
        page.open("p");
        page.element("a", language.text(L"Open in the browser"), {DomBuilder::attribute("href", widen(pointer.url))});
        page.close();
    } else if (!pointer.url.empty()) {
        page.element("p", language.text(L"This address is not on a Google domain, so it is not offered as a link."));
    }
    return page.finish(heading);
}

class GoogleDocumentHandler final : public IFormatHandler {
    [[nodiscard]] std::string_view name() const noexcept override { return "GoogleDocumentHandler"; }
    [[nodiscard]] std::span<const std::string_view> extensions() const noexcept override { return groups::googleDocument; }
    [[nodiscard]] uint64_t max_size() const noexcept override { return kMaxPointer; }
    [[nodiscard]] bool probe(std::string_view, Bytes prefix) const override { return parse(prefix).has_value(); }
    [[nodiscard]] Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        auto pointer = pointerOf(doc);
        if (!pointer) return std::unexpected(pointer.error());
        return doc::render(doc, side, false, cardOf(doc, **pointer));
    }
    [[nodiscard]] Result<PreviewPage> render_preview_page(const Document& doc, UINT side, size_t first) const override try {
        auto pointer = pointerOf(doc);
        if (!pointer) return std::unexpected(pointer.error());
        // The viewer keeps the page in the document's cache; the fields themselves stay in `content`.
        if (!doc.cache) doc.cache = rich::documentCache(pageOf(doc, **pointer), false);
        return richDocument().render_preview_page(doc, side, first);
    } catch (const wil::ResultException& e) {
        return fail("Cannot draw the shortcut", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("Out of memory", E_OUTOFMEMORY);
    }
    [[nodiscard]] Result<Properties> read_properties(const Document& doc) const override {
        auto pointer = pointerOf(doc);
        if (!pointer) return std::unexpected(pointer.error());
        return doc::properties(doc, cardOf(doc, **pointer));
    }
    [[nodiscard]] Result<std::wstring> extract_text(const Document& doc) const override {
        auto pointer = pointerOf(doc);
        if (!pointer) return std::unexpected(pointer.error());
        const auto& kind = kindOf(doc.extension);
        std::wstring text = std::format(L"{}\r\n", kind.application);
        const auto add = [&](std::wstring_view label, const std::string& value) {
            if (!value.empty()) text += std::format(L"{}: {}\r\n", doc.language.text(label), widen(value));
        };
        add(L"Account", (*pointer)->email);
        add(L"Document ID", (*pointer)->id);
        add(L"Address", (*pointer)->url);
        return text;
    }
};
}
const IFormatHandler& googleDocument() {
    static const GoogleDocumentHandler handler;
    return handler;
}
}
