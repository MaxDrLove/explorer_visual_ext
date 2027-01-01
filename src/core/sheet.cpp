#include "card.h"
#include "doc_common.h"
#include "sheet_paint.h"
#include "sheet_reader.h"

// Owner: sheet agent. Excel workbooks (.xlsx .xlsm .xltx .xltm): a scrollable Excel-like grid for the Preview pane, a
// thumbnail (the picture Excel saved, or a miniature of the first sheet) and the document properties. The package is
// read and drawn here; Excel is never involved, and neither are formulas: the values Excel cached are what is shown.
namespace eve {
namespace {
using sheet::Depth;
using sheet::Workbook;

// What one document parsed into; kept in Document::cache so that scrolling re-renders without reading the file again.
struct Loaded {
    Depth depth{};
    std::shared_ptr<const Workbook> book;
};

template<class Body> auto shielded(Body&& body) noexcept -> decltype(body()) {
    try {
        return body();
    } catch (const wil::ResultException& e) {
        return fail("Cannot read the workbook", e.GetErrorCode());
    } catch (const std::bad_alloc&) {
        return fail("The workbook is too large to preview", E_OUTOFMEMORY);
    } catch (...) {
        return fail("Cannot read the workbook", E_FAIL);
    }
}

Result<std::shared_ptr<const Workbook>> load(const Document& doc, Depth depth) {
    if (doc.cache) {
        const auto cached = std::static_pointer_cast<Loaded>(doc.cache);
        if (cached->depth >= depth) return cached->book;
    }
    auto book = sheet::readWorkbook(doc, depth);
    if (!book) return std::unexpected(book.error());
    doc.cache = std::make_shared<Loaded>(Loaded{depth, *book});
    return *book;
}

std::wstring joined(const std::vector<std::wstring>& names, size_t limit) {
    std::wstring out;
    for (const std::wstring& name : names) {
        if (!out.empty()) out += L", ";
        out += name;
        if (out.size() > limit) {
            out.resize(limit);
            return out + L"\u2026";
        }
    }
    return out;
}

Properties propertiesOf(const Document& doc, const Workbook& book) {
    const Language& language = doc.language;
    const auto say = [&](std::wstring_view english) { return std::wstring(language.text(english)); };
    Properties out;
    if (book.encrypted) {
        out.comment = say(L"Password protected");
        return out;
    }
    const auto add = [&](std::wstring_view label, std::wstring value) {
        if (!value.empty()) out.details.emplace_back(say(label), std::move(value));
    };
    add(L"Title", doc::tidy(book.title, 160));
    add(L"Author", doc::tidy(book.creator, 120));
    add(L"Last modified by", doc::tidy(book.modifiedBy, 120));
    add(L"Created", doc::dateText(book.created, true));
    add(L"Modified", doc::dateText(book.modified, true));
    add(L"Application", doc::tidy(book.application, 80));

    std::vector<std::wstring> visible, hidden, locked;
    uint64_t rows = 0;
    bool approximate = false;
    const sheet::Sheet* first = nullptr;
    for (const sheet::Sheet& sheet : book.sheets) {
        (sheet.hidden ? hidden : visible).push_back(sheet.name);
        if (sheet.locked) locked.push_back(sheet.name);
        if (sheet.part != sheet::Part::worksheet) continue;
        if (!sheet.hidden && !first && !(sheet.used.empty() && sheet.declared.empty())) first = &sheet;
        const bool declared = !sheet.declared.empty();
        const sheet::Range& range = declared ? sheet.declared : sheet.used;
        if (!range.empty()) rows += uint64_t{range.row2} - range.row1 + 1;
        approximate = approximate || (sheet.truncated && !declared);
    }
    const size_t count = visible.size() + hidden.size();
    const std::wstring rowText = sheet::grouped(rows, language) + (approximate ? L"+" : L"");
    out.comment = std::format(L"{} {}", count, say(count == 1 ? L"sheet" : L"sheets"));
    if (rows) out.comment += std::format(L" | {} {}", rowText, say(rows == 1 ? L"row" : L"rows"));
    if (const auto author = doc::tidy(book.creator, 60); !author.empty()) out.comment += L" | " + author;

    add(L"Sheets", joined(visible, 160));
    if (first) {
        const sheet::Range& range = first->used.empty() ? first->declared : first->used;
        add(L"Used range", sheet::rangeText(range));
        out.columns = uint64_t{range.column2} - range.column1 + 1;
    }
    if (rows) add(L"Rows", rowText);
    add(L"Hidden sheets", joined(hidden, 160));
    if (book.macros) add(L"Macros", L"VBA");
    if (book.locked) locked.insert(locked.begin(), say(L"Workbook"));
    add(L"Protected", joined(locked, 160));
    return out;
}

// The pictures of a password-protected workbook cannot be drawn, so it gets a card that says so.
Result<Bitmap> lockedCard(const Document& doc, UINT side, bool preview) {
    CardSpec card;
    card.title = std::wstring(doc.language.text(L"Password protected"));
    return drawCard(doc, side, preview, card);
}

class SpreadsheetHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "SpreadsheetHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override {
        static constexpr std::string_view list[]{".xlsx", ".xlsm", ".xltx", ".xltm"};
        return list;
    }
    // Open XML workbooks are ZIP packages; a password-protected one is an OLE compound file.
    bool probe(std::string_view, Bytes prefix) const override {
        static constexpr unsigned zip[]{'P', 'K', 3, 4}, ole[]{0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1};
        const auto starts = [&](const auto& signature) {
            if (prefix.size() < std::size(signature)) return false;
            for (size_t i = 0; i < std::size(signature); ++i)
                if (octet(prefix, i) != signature[i]) return false;
            return true;
        };
        return starts(zip) || starts(ole);
    }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        return shielded([&]() -> Result<Bitmap> {
            // Excel's own picture is used when it is not much smaller than what is asked for.
            if (auto picture = sheet::embeddedThumbnail(doc)) {
                auto bitmap = scale(picture->get(), side);
                if (bitmap.width * 2 >= side || bitmap.height * 2 >= side) {
                    sheet::stampGreenBadge(bitmap, doc);
                    return bitmap;
                }
            }
            auto book = load(doc, Depth::thumbnail);
            if (!book) return std::unexpected(book.error());
            if ((*book)->encrypted) return typeIcon(iconLabel(doc.extension), sheet::excelGreen, side);
            auto card = sheet::paintCard(doc, **book, side);
            sheet::stampGreenBadge(card, doc);
            return card;
        });
    }
    Result<Bitmap> render_preview(const Document& doc, UINT side) const override {
        auto page = render_preview_page(doc, side, 0);
        if (!page) return std::unexpected(page.error());
        return std::move(page->bitmap);
    }
    Result<PreviewPage> render_preview_page(const Document& doc, UINT side, size_t first) const override {
        return shielded([&]() -> Result<PreviewPage> {
            auto book = load(doc, Depth::preview);
            if (!book) return std::unexpected(book.error());
            if ((*book)->encrypted) {
                auto card = lockedCard(doc, side, true);
                if (!card) return std::unexpected(card.error());
                return PreviewPage{std::move(*card)};
            }
            const Viewport size = pageSize(doc, side);
            const float density = static_cast<float>(std::clamp<UINT>(doc.view.dpi, 96, 384)) / 96.f;
            return sheet::paintPage(doc, **book, size.width, size.height, density, first);
        });
    }
    Result<Properties> read_properties(const Document& doc) const override {
        return shielded([&]() -> Result<Properties> {
            auto book = load(doc, Depth::properties);
            if (!book) return std::unexpected(book.error());
            return propertiesOf(doc, **book);
        });
    }
};
}
const IFormatHandler& spreadsheet() {
    static SpreadsheetHandler handler;
    return handler;
}
}
