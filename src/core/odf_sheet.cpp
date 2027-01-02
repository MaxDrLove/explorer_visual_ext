#include "odf_view.h"
#include "tools.h"
#include <unordered_set>

// OpenDocument spreadsheets -> the grid model of the workbook preview. Calc stores the text it shows next to every value, so
// each cell is kept as that text (right-aligned for numbers, dates and times); formulas, styles and charts are not read.
#if ENABLE_EBOOK
namespace eve::doc {
namespace {
constexpr uint32_t kPlain = 0, kNumber = 1, kCentered = 2;   // indexes into Workbook::formats
constexpr uint32_t kMaxRepeatedCells = 64, kMaxRepeatedRows = 64;
constexpr uint32_t kColumns = sheet::maxColumns, kRows = sheet::maxRows;

struct Measures {
    std::unordered_map<std::string, float> columnWidth;   // column style -> characters
    std::unordered_set<std::string> hiddenTables;         // table styles with display="false"
};

Measures measuresOf(const Node& content) {
    Measures measures;
    for (const Node* style : content.all("style", 20000)) {
        const std::string name(style->attr("name"));
        const auto family = style->attr("family");
        if (name.empty()) continue;
        if (iequals(family, "table-column")) {
            if (const Node* props = style->child("table-column-properties"))
                if (const double px = odfPixels(props->attr("column-width")); px > 0)
                    measures.columnWidth[name] = static_cast<float>(std::max(0.0, (px - 5) / 7));   // 7 px a character, 5 px padding
        } else if (iequals(family, "table")) {
            if (const Node* props = style->child("table-properties"); props && iequals(props->attr("display"), "false"))
                measures.hiddenTables.insert(name);
        }
    }
    return measures;
}

uint32_t repeatOf(const Node& node, std::string_view attribute, uint32_t limit) {
    return static_cast<uint32_t>(std::clamp<uint64_t>(count(node.attr(attribute)).value_or(1), 1, limit));
}

class SheetReader {
    const Measures& measures_;
    sheet::Sheet sheet_;
    std::unordered_map<std::wstring, uint32_t> texts_;
    uint32_t rowsSeen_{};
    bool stop_{};

    struct Shown {
        std::wstring text;
        uint32_t format{kPlain};
    };
    uint32_t textIndex(std::wstring text) {
        const auto [found, added] = texts_.try_emplace(std::move(text), static_cast<uint32_t>(sheet_.texts.size()));
        if (added) sheet_.texts.push_back(found->first);
        return found->second;
    }
    // What the cell shows, and how it lines up.
    [[nodiscard]] static Shown shown(const Node& cell) {
        std::string text;
        for (const Node& p : cell.children) {
            if (!p.is("p")) continue;
            if (!text.empty()) text += '\n';
            text += p.content();
        }
        if (text.empty()) {
            for (const char* key : {"string-value", "value", "date-value", "time-value", "boolean-value"}) {
                if (const auto value = cell.attr(key); !value.empty()) {
                    text = std::string(value);
                    break;
                }
            }
        }
        Shown out;
        out.text = widen(text);
        if (out.text.size() > sheet::maxCellChars) out.text.resize(sheet::maxCellChars);
        const auto type = cell.attr("value-type");
        if (iequals(type, "float") || iequals(type, "percentage") || iequals(type, "currency") || iequals(type, "date") ||
            iequals(type, "time"))
            out.format = kNumber;
        else if (iequals(type, "boolean"))
            out.format = kCentered;
        return out;
    }
    void columns(const Node& parent, uint32_t& column) {
        for (const Node& c : parent.children) {
            if (c.is("table-column")) {
                const uint32_t repeat = repeatOf(c, "number-columns-repeated", sheet::maxSheetColumn);
                const auto found = measures_.columnWidth.find(std::string(c.attr("style-name")));
                const auto visibility = c.attr("visibility");
                const bool hidden = iequals(visibility, "collapse") || iequals(visibility, "filter");
                if ((found != measures_.columnWidth.end() || hidden) && sheet_.columns.size() < sheet::maxColumnSpans)
                    sheet_.columns.push_back({column, column + repeat - 1, found != measures_.columnWidth.end() ? found->second : 0.f, hidden});
                column += repeat;
            } else if (c.is("table-column-group") || c.is("table-header-columns") || c.is("table-columns")) {
                columns(c, column);
            }
        }
    }
    void row(const Node& r) {
        const uint32_t repeat = repeatOf(r, "number-rows-repeated", sheet::maxSheetRow);
        std::vector<sheet::Cell> cells;
        std::vector<sheet::Merge> merges;   // of the first row of a repeated one
        uint32_t column = 1;
        for (const Node& c : r.children) {
            const bool covered = c.is("covered-table-cell");
            if (!covered && !c.is("table-cell")) continue;
            const uint32_t times = repeatOf(c, "number-columns-repeated", sheet::maxSheetColumn);
            if (!covered && column <= kColumns) {
                const Shown content = shown(c);
                if (!content.text.empty()) {
                    const uint32_t index = textIndex(content.text);
                    const uint32_t copies = std::min({times, kMaxRepeatedCells, kColumns - column + 1});
                    for (uint32_t k = 0; k < copies; ++k)
                        cells.push_back({.column = column + k, .style = content.format, .number = 0, .text = index, .kind = sheet::Kind::text});
                    const uint32_t across = repeatOf(c, "number-columns-spanned", kColumns);
                    const uint32_t down = repeatOf(c, "number-rows-spanned", kRows);
                    if ((across > 1 || down > 1) && merges.size() < 256)
                        merges.push_back({rowsSeen_ + 1, column, rowsSeen_ + down, std::min(column + across - 1, kColumns)});
                }
            }
            column += times;
        }
        const uint32_t first = rowsSeen_ + 1;
        rowsSeen_ = static_cast<uint32_t>(std::min<uint64_t>(uint64_t{rowsSeen_} + repeat, 0x7fffffff));
        if (cells.empty()) return;   // trailing and spacer rows are stored as one repeated empty row
        if (first > kRows) {
            sheet_.truncated = true;
            stop_ = true;
            return;
        }
        const uint32_t copies = std::min({repeat, kMaxRepeatedRows, kRows - first + 1});
        const auto visibility = r.attr("visibility");
        const bool hidden = iequals(visibility, "collapse") || iequals(visibility, "filter");
        for (uint32_t k = 0; k < copies; ++k) {
            sheet::Row out;
            out.number = first + k;
            out.hidden = hidden;
            out.cells = cells;
            sheet_.rows.push_back(std::move(out));
        }
        sheet::Range& used = sheet_.used;
        const uint32_t last = first + copies - 1;
        const uint32_t left = cells.front().column, right = cells.back().column;
        if (used.empty()) used = {first, left, last, right};
        else used = {std::min(used.row1, first), std::min(used.column1, left), std::max(used.row2, last), std::max(used.column2, right)};
        for (const auto& merge : merges)
            if (sheet_.merges.size() < sheet::maxMerges) sheet_.merges.push_back(merge);
    }
    void rows(const Node& parent) {
        for (const Node& c : parent.children) {
            if (stop_) return;
            if (c.is("table-row")) row(c);
            else if (c.is("table-header-rows") || c.is("table-rows") || c.is("table-row-group")) rows(c);
        }
    }

public:
    explicit SheetReader(const Measures& measures) : measures_(measures) {}
    sheet::Sheet read(const Node& table) {
        sheet_.name = widen(table.attr("name"));
        sheet_.hidden = measures_.hiddenTables.contains(std::string(table.attr("style-name")));
        sheet_.loaded = true;
        uint32_t column = 1;
        columns(table, column);
        rows(table);
        return std::move(sheet_);
    }
};
}

Result<std::shared_ptr<sheet::Workbook>> odfSheets(const Package& package) {
    const auto content = readXml(package, "content.xml", sheet::maxPart);
    if (!content) return fail("The spreadsheet is too large or unreadable", WINCODEC_ERR_BADIMAGE);
    const Node* body = content->find("spreadsheet");
    if (!body) return fail("Not an OpenDocument spreadsheet", WINCODEC_ERR_BADIMAGE);
    const Measures measures = measuresOf(*content);
    auto book = std::make_shared<sheet::Workbook>();
    book->formats = {sheet::Format{}, sheet::Format{.horizontal = sheet::Horizontal::right},
                     sheet::Format{.horizontal = sheet::Horizontal::center}};
    for (const Node& table : body->children) {
        if (!table.is("table")) continue;
        if (book->sheets.size() >= sheet::maxSheets) break;
        book->sheets.push_back(SheetReader(measures).read(table));
    }
    if (book->sheets.empty()) return fail("The spreadsheet has no sheets", WINCODEC_ERR_BADIMAGE);
    return book;
}
}
#endif
