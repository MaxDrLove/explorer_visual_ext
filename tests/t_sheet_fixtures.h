#pragma once
#include "harness.h"
#include "sheet_draw.h"
#include "sheet_format.h"
#include "sheet_layout.h"
#include "sheet_paint.h"
#include "sheet_reader.h"

// In-memory .xlsx workbooks for the spreadsheet tests: a builder that writes the package parts, cell helpers and a few
// ready-made workbooks (a minimal one, a richly formatted budget, a long ledger) plus an OLE container that looks like
// a password-protected workbook.
namespace sheettest {
using namespace tests;
using namespace eve;

inline constexpr std::string_view xmlHead = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
inline constexpr std::string_view mainNs = "xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"";
inline constexpr std::string_view relNs = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";

// A value as text for failure messages.
template<class T> std::string describe(const T& value) {
    if constexpr (std::is_convertible_v<const T&, std::wstring_view>) return "\"" + narrow(std::wstring_view(value)) + "\"";
    else if constexpr (std::is_convertible_v<const T&, std::string_view>) return "\"" + std::string(std::string_view(value)) + "\"";
    else if constexpr (std::is_enum_v<T>) return std::to_string(static_cast<long long>(value));
    else if constexpr (std::is_same_v<T, bool>) return value ? "true" : "false";
    else return std::format("{}", value);
}
}
// CHECK that also shows both values when they differ.
#define EQUAL(actual, expected) do { const auto& actual_ = (actual); const auto& expected_ = (expected); \
    if (!(actual_ == expected_)) throw std::runtime_error(std::format("{}:{}: {} == {} (was {}, expected {})", \
        __FILE__, __LINE__, #actual, #expected, sheettest::describe(actual_), sheettest::describe(expected_))); } while (false)
// Same for "greater than".
#define MORE(actual, limit) do { const auto& actual_ = (actual); const auto& limit_ = (limit); \
    if (!(actual_ > limit_)) throw std::runtime_error(std::format("{}:{}: {} > {} (was {}, limit {})", \
        __FILE__, __LINE__, #actual, #limit, sheettest::describe(actual_), sheettest::describe(limit_))); } while (false)
namespace sheettest {

// ---- cells -----------------------------------------------------------------------------------------------------
inline std::string attribute(std::string_view name, int value) {
    return value ? std::format(" {}=\"{}\"", name, value) : std::string();
}
inline std::string num(std::string_view ref, double value, int style = 0) {
    return std::format("<c r=\"{}\"{}><v>{}</v></c>", ref, attribute("s", style), value);
}
inline std::string str(std::string_view ref, std::string_view text, int style = 0) {
    return std::format("<c r=\"{}\"{} t=\"inlineStr\"><is><t xml:space=\"preserve\">{}</t></is></c>", ref,
                       attribute("s", style), text);
}
inline std::string shared(std::string_view ref, int index, int style = 0) {
    return std::format("<c r=\"{}\"{} t=\"s\"><v>{}</v></c>", ref, attribute("s", style), index);
}
inline std::string flag(std::string_view ref, bool value) {
    return std::format("<c r=\"{}\" t=\"b\"><v>{}</v></c>", ref, value ? 1 : 0);
}
inline std::string failure(std::string_view ref, std::string_view code) {
    return std::format("<c r=\"{}\" t=\"e\"><v>{}</v></c>", ref, code);
}
inline std::string formula(std::string_view ref, std::string_view expression, double cached, int style = 0) {
    return std::format("<c r=\"{}\"{}><f>{}</f><v>{}</v></c>", ref, attribute("s", style), expression, cached);
}
inline std::string row(int number, std::string_view cells, std::string_view attributes = {}) {
    return std::format("<row r=\"{}\"{}{}>{}</row>", number, attributes.empty() ? "" : " ", attributes, cells);
}
// A worksheet part. `tail` goes after <sheetData> (mergeCells, sheetProtection, ...); `head` between <dimension> and
// <sheetData> (sheetFormatPr, cols).
inline std::string worksheet(std::string_view dimension, std::string_view rows, std::string_view head = {},
                             std::string_view tail = {}) {
    return std::format("{}<worksheet {}>{}{}<sheetData>{}</sheetData>{}</worksheet>", xmlHead, mainNs,
                       dimension.empty() ? "" : std::format("<dimension ref=\"{}\"/>", dimension), head, rows, tail);
}

// ---- the package -------------------------------------------------------------------------------------------------
struct Page {
    std::string name, xml, state;
    std::string kind = "worksheet";   // relationship type: worksheet, chartsheet, dialogsheet, macrosheet
};
struct Book {
    std::vector<Page> pages;
    std::string styles, sharedStrings, workbookPr, workbookTail, core, app, theme;
    std::string packageRels;   // further relationships of the package itself (a thumbnail, ...)
    std::vector<std::pair<std::string, Buffer>> extra;   // any further parts (thumbnail, vbaProject.bin, ...)
    size_t junkBefore = 0, junkAfter = 0;                // empty parts written before and after the real ones
    bool store = false;

    [[nodiscard]] Buffer zip() const {
        std::vector<std::pair<std::string, Buffer>> parts;
        const auto add = [&](std::string name, std::string_view data) { parts.emplace_back(std::move(name), buffer(data)); };
        for (size_t i = 0; i < junkBefore; ++i) parts.emplace_back(std::format("before/{}.bin", i), Buffer{});
        add("[Content_Types].xml", std::string(xmlHead) +
            "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
            "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
            "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
            "</Types>");
        add("_rels/.rels", std::string(xmlHead) +
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rId1\" Type=\"" + std::string(relNs) + "/officeDocument\" Target=\"xl/workbook.xml\"/>" +
            packageRels + "</Relationships>");
        std::string sheets, rels;
        for (size_t i = 0; i < pages.size(); ++i) {
            const Page& page = pages[i];
            const auto folder = page.kind == "chartsheet" ? "chartsheets" : "worksheets";
            const auto path = std::format("{}/sheet{}.xml", folder, i + 1);
            sheets += std::format("<sheet name=\"{}\" sheetId=\"{}\"{} r:id=\"rId{}\"/>", page.name, i + 1,
                                  page.state.empty() ? "" : std::format(" state=\"{}\"", page.state), i + 1);
            rels += std::format("<Relationship Id=\"rId{}\" Type=\"{}/{}\" Target=\"{}\"/>", i + 1, relNs, page.kind, path);
            add("xl/" + path, page.xml);
        }
        if (!styles.empty()) {
            rels += std::format("<Relationship Id=\"rId900\" Type=\"{}/styles\" Target=\"styles.xml\"/>", relNs);
            add("xl/styles.xml", styles);
        }
        if (!sharedStrings.empty()) {
            rels += std::format("<Relationship Id=\"rId901\" Type=\"{}/sharedStrings\" Target=\"sharedStrings.xml\"/>", relNs);
            add("xl/sharedStrings.xml", sharedStrings);
        }
        if (!theme.empty()) {
            rels += std::format("<Relationship Id=\"rId902\" Type=\"{}/theme\" Target=\"theme/theme1.xml\"/>", relNs);
            add("xl/theme/theme1.xml", theme);
        }
        add("xl/workbook.xml", std::format("{}<workbook {} xmlns:r=\"{}\">{}<sheets>{}</sheets>{}</workbook>", xmlHead,
                                           mainNs, relNs, workbookPr, sheets, workbookTail));
        add("xl/_rels/workbook.xml.rels", std::format("{}<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">{}</Relationships>", xmlHead, rels));
        if (!core.empty()) add("docProps/core.xml", core);
        if (!app.empty()) add("docProps/app.xml", app);
        for (const auto& part : extra) parts.push_back(part);
        for (size_t i = 0; i < junkAfter; ++i) parts.emplace_back(std::format("after/{}.bin", i), Buffer{});
        return packZipBytes(parts, store);
    }
};

inline std::string coreXml(std::string_view title, std::string_view creator, std::string_view modifiedBy = {},
                           std::string_view created = "2025-01-06T09:30:00Z", std::string_view modified = "2025-03-14T17:05:00Z") {
    return std::format("{}<cp:coreProperties xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
                       "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:dcterms=\"http://purl.org/dc/terms/\" "
                       "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\"><dc:title>{}</dc:title><dc:creator>{}</dc:creator>"
                       "<cp:lastModifiedBy>{}</cp:lastModifiedBy><dcterms:created xsi:type=\"dcterms:W3CDTF\">{}</dcterms:created>"
                       "<dcterms:modified xsi:type=\"dcterms:W3CDTF\">{}</dcterms:modified></cp:coreProperties>",
                       xmlHead, title, creator, modifiedBy, created, modified);
}
inline std::string appXml(std::string_view application = "Microsoft Excel") {
    return std::format("{}<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\">"
                       "<Application>{}</Application></Properties>", xmlHead, application);
}

// ---- styles ------------------------------------------------------------------------------------------------------
// The cellXfs of richStyles(), by index.
namespace xf {
inline constexpr int plain = 0, bold = 1, header = 2, money = 3, date = 4, percent = 5, decorated = 6, dateTime = 7,
                     text = 8, tinted = 9, red = 10, total = 11;
}
inline std::string richStyles() {
    return std::string(xmlHead) + "<styleSheet " + std::string(mainNs) + ">"
        "<numFmts count=\"2\"><numFmt numFmtId=\"164\" formatCode=\"#,##0.00&quot; \u20ac&quot;\"/>"
        "<numFmt numFmtId=\"165\" formatCode=\"0.0%\"/></numFmts>"
        "<fonts count=\"4\">"
        "<font><sz val=\"11\"/><color theme=\"1\"/><name val=\"Calibri\"/></font>"
        "<font><b/><sz val=\"11\"/><color theme=\"1\"/><name val=\"Calibri\"/></font>"
        "<font><b/><sz val=\"11\"/><color rgb=\"FFFFFFFF\"/><name val=\"Calibri\"/></font>"
        "<font><i/><u/><strike/><sz val=\"14\"/><color rgb=\"FFC00000\"/><name val=\"Arial\"/></font>"
        "</fonts>"
        "<fills count=\"4\">"
        "<fill><patternFill patternType=\"none\"/></fill>"
        "<fill><patternFill patternType=\"gray125\"/></fill>"
        "<fill><patternFill patternType=\"solid\"><fgColor rgb=\"FF217346\"/><bgColor indexed=\"64\"/></patternFill></fill>"
        "<fill><patternFill patternType=\"solid\"><fgColor theme=\"4\" tint=\"0.79998\"/><bgColor indexed=\"64\"/></patternFill></fill>"
        "</fills>"
        "<borders count=\"2\">"
        "<border><left/><right/><top/><bottom/><diagonal/></border>"
        "<border><left style=\"thin\"><color auto=\"1\"/></left><right style=\"thin\"><color auto=\"1\"/></right>"
        "<top style=\"medium\"><color rgb=\"FFFF0000\"/></top><bottom style=\"double\"><color auto=\"1\"/></bottom><diagonal/></border>"
        "</borders>"
        "<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>"
        "<cellXfs count=\"12\">"
        "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/>"
        "<xf numFmtId=\"0\" fontId=\"1\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyFont=\"1\"/>"
        "<xf numFmtId=\"0\" fontId=\"2\" fillId=\"2\" borderId=\"0\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\" applyAlignment=\"1\">"
        "<alignment horizontal=\"center\" vertical=\"center\"/></xf>"
        "<xf numFmtId=\"164\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyNumberFormat=\"1\"/>"
        "<xf numFmtId=\"14\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyNumberFormat=\"1\"/>"
        "<xf numFmtId=\"165\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyNumberFormat=\"1\"/>"
        "<xf numFmtId=\"0\" fontId=\"3\" fillId=\"3\" borderId=\"1\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\">"
        "<alignment horizontal=\"right\" vertical=\"top\" wrapText=\"1\" indent=\"2\"/></xf>"
        "<xf numFmtId=\"22\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyNumberFormat=\"1\"/>"
        "<xf numFmtId=\"49\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyNumberFormat=\"1\"/>"
        "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"3\" borderId=\"0\" xfId=\"0\" applyFill=\"1\"/>"
        "<xf numFmtId=\"3\" fontId=\"3\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyFont=\"1\"/>"
        "<xf numFmtId=\"164\" fontId=\"1\" fillId=\"3\" borderId=\"1\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\"/>"
        "</cellXfs></styleSheet>";
}

// ---- ready-made workbooks ----------------------------------------------------------------------------------------
// One sheet, three rows: A1 text, B1 number, A2..C3 a few values.
inline Book minimal() {
    Book book;
    book.pages.push_back({"Sheet1", worksheet("A1:C3",
        row(1, str("A1", "Name") + str("B1", "Qty") + str("C1", "Price")) +
        row(2, str("A2", "Apples") + num("B2", 3) + num("C2", 1.25)) +
        row(3, str("A3", "Pears") + num("B3", 12) + num("C3", 0.5)))});
    return book;
}

// A budget-like workbook with shared strings, styles, merges, a hidden row and column, widths and document properties.
inline Book budget() {
    Book book;
    book.styles = richStyles();
    book.core = coreXml("Household budget", "Camille Laurent", "Idris Mbeki");
    book.app = appXml();
    book.sharedStrings = std::string(xmlHead) + "<sst " + std::string(mainNs) + " count=\"9\" uniqueCount=\"8\">"
        "<si><t>Household budget 2025</t></si><si><t>Category</t></si><si><t>Jan</t></si><si><t>Feb</t></si>"
        "<si><t>Rent</t></si><si><t>Groceries</t></si><si><r><rPr><b/></rPr><t>Total</t></r><r><t xml:space=\"preserve\"> (EUR)</t></r></si>"
        "<si><t>Note</t><rPh sb=\"0\" eb=\"1\"><t>PHONETIC</t></rPh></si></sst>";
    std::string rows;
    rows += row(1, shared("A1", 0, xf::bold), "ht=\"30\" customHeight=\"1\"");
    rows += row(3, shared("A3", 1, xf::header) + shared("B3", 2, xf::header) + shared("C3", 3, xf::header), "ht=\"22\" customHeight=\"1\"");
    rows += row(4, shared("A4", 4) + num("B4", 1150, xf::money) + num("C4", 1150, xf::money));
    rows += row(5, shared("A5", 5) + num("B5", 412.5, xf::money) + num("C5", 398.2, xf::money));
    rows += row(6, shared("A6", 7) + num("B6", -30, xf::money) + num("C6", 0.07, xf::percent), "hidden=\"1\"");
    rows += row(7, shared("A7", 6, xf::total) + formula("B7", "SUM(B4:B6)", 1532.5, xf::total) + formula("C7", "SUM(C4:C6)", 1548.27, xf::total));
    rows += row(9, num("A9", 45000, xf::date) + num("B9", 45000.75, xf::dateTime) + str("C9", "00123", xf::text));
    rows += row(10, flag("A10", true) + flag("B10", false) + failure("C10", "#DIV/0!"));
    book.pages.push_back({"Budget", worksheet("A1:C10", rows,
        "<sheetViews><sheetView showGridLines=\"0\" workbookViewId=\"0\"/></sheetViews>"
        "<sheetFormatPr defaultRowHeight=\"15\" defaultColWidth=\"10\"/>"
        "<cols><col min=\"1\" max=\"1\" width=\"24\" customWidth=\"1\"/><col min=\"2\" max=\"3\" width=\"14.5\" customWidth=\"1\"/>"
        "<col min=\"4\" max=\"5\" width=\"9\" hidden=\"1\" customWidth=\"1\"/></cols>",
        "<mergeCells count=\"1\"><mergeCell ref=\"A1:C1\"/></mergeCells>")});
    book.pages.push_back({"Archive", worksheet("A1", row(1, str("A1", "old")))});
    return book;
}

inline std::string columnLetters(int column) { return narrow(sheet::columnName(static_cast<uint32_t>(column))); }

// A long single-sheet ledger: `rows` rows of `columns` cells that cycle through a number, a name and an amount.
inline Book ledger(int rows, int columns = 3) {
    Book book;
    book.styles = richStyles();
    std::string data;
    for (int r = 1; r <= rows; ++r) {
        std::string cells;
        for (int c = 1; c <= columns; ++c) {
            const auto ref = std::format("{}{}", columnLetters(c), r);
            cells += c % 3 == 2 ? str(ref, std::format("Customer {}", r)) : num(ref, r * 1.5 + c, c % 3 == 0 ? xf::money : 0);
        }
        data += row(r, cells);
    }
    book.pages.push_back({"Ledger", worksheet(std::format("A1:{}{}", columnLetters(columns), rows), data)});
    return book;
}

// An OLE compound file with an "EncryptedPackage" stream in its directory, as Excel writes for a workbook that is
// protected by a password. Nothing else in it is valid.
inline Buffer encryptedWorkbook() {
    Buffer file(512 * 3, std::byte{0});
    constexpr unsigned char magic[8]{0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1};
    for (size_t i = 0; i < 8; ++i) file[i] = static_cast<std::byte>(magic[i]);
    put(file, 0x18, 0x3e, 2);
    put(file, 0x1a, 3, 2);
    put(file, 0x1c, 0xfffe, 2);
    put(file, 0x1e, 9, 2);
    put(file, 0x20, 6, 2);
    put(file, 0x2c, 1);                  // one FAT sector
    put(file, 0x30, 1);                  // the directory starts in sector 1
    put(file, 0x38, 0x1000);
    put(file, 0x4c, 0);                  // the FAT is sector 0
    for (size_t i = 1; i < 109; ++i) put(file, 0x4c + 4 * i, 0xffffffff);
    put(file, 512 + 0, 0xfffffffd);      // sector 0 is a FAT sector
    put(file, 512 + 4, 0xfffffffe);      // sector 1 ends the directory chain
    const auto entry = [&](size_t index, std::u16string_view name, unsigned type) {
        const size_t at = 1024 + index * 128;
        for (size_t i = 0; i < name.size(); ++i) put(file, at + 2 * i, name[i], 2);
        put(file, at + 64, (name.size() + 1) * 2, 2);
        file[at + 66] = static_cast<std::byte>(type);
    };
    entry(0, u"Root Entry", 5);
    entry(1, u"EncryptedPackage", 2);
    return file;
}

// ---- pixel helpers -----------------------------------------------------------------------------------------------
inline bool same(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height && std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}
// Opaque pixels within +-4 per channel of 0xRRGGBB.
inline size_t countNear(const Bitmap& image, UINT rgb) {
    size_t n = 0;
    const int r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255;
    for (size_t i = 0; i < size_t(image.width) * image.height; ++i) {
        const BYTE* p = image.bits + 4 * i;
        n += p[3] == 255 && std::abs(p[2] - r) <= 4 && std::abs(p[1] - g) <= 4 && std::abs(p[0] - b) <= 4;
    }
    return n;
}
inline Document openBook(const Book& book, bool french = false) {
    const auto zip = book.zip();
    return french ? openFrench(".xlsx", zip) : openEnglish(".xlsx", zip);
}
inline std::shared_ptr<const sheet::Workbook> read(const Document& doc, sheet::Depth depth = sheet::Depth::preview) {
    return take(sheet::readWorkbook(doc, depth));
}

// ---- damaged packages --------------------------------------------------------------------------------------------
inline size_t le16at(const Buffer& b, size_t at) {
    return size_t{std::to_integer<unsigned>(b.at(at))} | size_t{std::to_integer<unsigned>(b.at(at + 1))} << 8;
}
// The offset of the central directory entry called `name`; the size of the file when there is none.
inline size_t centralEntry(const Buffer& zip, std::string_view name) {
    for (size_t at = 0; at + 46 <= zip.size(); ++at) {
        if (zip[at] != std::byte{'P'} || zip[at + 1] != std::byte{'K'} || zip[at + 2] != std::byte{1} ||
            zip[at + 3] != std::byte{2})
            continue;
        const size_t length = le16at(zip, at + 28);
        if (at + 46 + length <= zip.size() &&
            std::string_view(reinterpret_cast<const char*>(zip.data()) + at + 46, length) == name)
            return at;
    }
    return zip.size();
}
// Central directory fields: flags +8 (2 bytes), method +10 (2), compressed size +20 (4), size +24 (4).
inline Buffer patched(Buffer zip, std::string_view name, size_t field, uint64_t value, size_t bytes) {
    const size_t at = centralEntry(zip, name);
    CHECK(at < zip.size());
    put(zip, at + field, value, bytes);
    return zip;
}
// The same package with the part `from` listed under `to` (same length), as if the part were missing.
inline Buffer renamed(Buffer zip, std::string_view from, std::string_view to) {
    CHECK(from.size() == to.size());
    const size_t at = centralEntry(zip, from);
    CHECK(at < zip.size());
    for (size_t i = 0; i < to.size(); ++i) zip[at + 46 + i] = static_cast<std::byte>(to[i]);
    return zip;
}
// A workbook whose only worksheet carries `filler` bytes of blanks between its two rows.
inline Book padded(size_t filler) {
    Book book;
    book.pages.push_back({"Padded", std::string(xmlHead) + "<worksheet " + std::string(mainNs) +
                                        "><dimension ref=\"A1:A2\"/><sheetData>" + row(1, num("A1", 1)) +
                                        std::string(filler, ' ') + row(2, num("A2", 2)) + "</sheetData></worksheet>"});
    return book;
}
}
