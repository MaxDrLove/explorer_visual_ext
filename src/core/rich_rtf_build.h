#pragma once
#include "rich_dom.h"
#include "rich_rtf_model.h"
#include <array>

// The DOM half of the RTF reader (rich_rtf.cpp): the reader reports text, breaks, pictures, list markers, table cells and
// text boxes as it meets them, and the builder shapes them into the tree that rich_rtf.h describes. It owns the layout
// decisions (runs that merge, the no-break space that keeps runs of blanks, hanging indents, the column grid of a table)
// and the node budget. The reader runs twice over a document: a counting pass only learns the dominant font size, so that
// the building pass can express every other size relative to it.
namespace eve::rich::rtf {
struct Image {
    std::wstring source;   // the data: URI
    int width{};           // CSS pixels
    int height{};
};

class Builder {
public:
    Builder(const Resources& resources, bool counting, int bodySize);

    void text(std::wstring_view text, const CharFormat& format);
    void tab();
    void lineBreak();
    void picture(Image image);
    void missingPicture();
    void anchor(const std::wstring& name);
    void beginLink(std::wstring href);
    void endLink();
    void marker(std::wstring text, const CharFormat& format);   // the list label of the paragraph being read
    void endParagraph(const ParaFormat& format);
    void pageBreak(const ParaFormat& format, bool section);
    void continuousSection();                                     // the section break just made does not start a page

    void beginRow(const RowDef& row, const ParaFormat& format);
    void endCell(const ParaFormat& format);
    void endRow(const ParaFormat& format);
    [[nodiscard]] bool inRow() const noexcept;

    [[nodiscard]] bool beginBox();     // false when text boxes nest too deeply: the caller then skips the box
    void endBox(const ParaFormat& format);

    void finish(const ParaFormat& format);
    [[nodiscard]] Tree take();

    [[nodiscard]] bool full() const noexcept { return full_; }   // the node budget is spent: the rest of the input is ignored
    [[nodiscard]] bool clipped() const noexcept { return clipped_; }
    [[nodiscard]] bool hasContent() const noexcept { return seen_ != 0; }   // some visible text or picture was reported
    [[nodiscard]] int dominantSize() const noexcept;                        // the most used font size, in half-points

private:
    struct Style {
        int font{-1};
        int size{};          // half-points
        uint32_t color{};
        uint32_t back{};
        int spacing{};
        bool bold{}, italic{}, underline{}, strike{}, caps{}, smallCaps{}, rtl{}, symbol{};
        int8_t script{};
        bool operator==(const Style&) const = default;
    };
    struct Cell {
        NodePtr node;        // the <td>
        CellDef def;
        int left{};          // edges in twips
        int right{};
    };
    struct Row {
        std::vector<Cell> cells;
        bool header{};
        int left{};
        int gap{};
        Border border[6];
    };
    struct Frame {
        NodePtr box;                 // the <div> of a text box; empty for the document itself
        Node* container{};
        // the paragraph being read
        Node* p{};
        Node* line{};                // where runs go: the <p>, or the <a> of the open link
        Node* lastText{};            // the last run, which the next one may extend
        Style lastStyle;
        bool space{true};            // the next blank would collapse: write it as a no-break space
        bool visible{};
        bool marked{};
        std::wstring markerText;
        Style markerStyle;
        std::vector<NodePtr> deferred;   // text boxes anchored in the open paragraph, placed after it
        std::wstring link;
        bool afterBreak{};
        Node* sectionBreak{};
        // tables
        std::vector<Row> rows;
        std::vector<int> edges;      // column edges (twips) of `rows`, sorted, rows' own edges snapped to them
        bool rowOpen{};
        bool rowDiscard{};
        bool cellDiscard{};
        Row row;
        RowDef def;
        size_t cellIndex{};
        NodePtr cell;
    };

    Frame& frame() noexcept { return frames_.back(); }
    bool reserve(size_t nodes);
    void count(std::wstring_view text, const CharFormat& format);
    Style styleOf(const CharFormat& format, std::wstring_view text) const;
    std::wstring runStyle(const Style& style) const;
    Node* host(Frame& f);
    Node* openLine(Frame& f);
    void openLink(Frame& f);
    void closeParagraph(Frame& f, const ParaFormat& format);
    void styleParagraph(Node& p, const ParaFormat& format, int markerWidth);
    void flushTable(Frame& f);
    void finishCell(Frame& f);
    void finishFrame(Frame& f, const ParaFormat& format);
    void resetParagraph(Frame& f);
    void place(Frame& f, NodePtr node);

    const Resources& resources_;
    const bool counting_;
    const int body_;
    bool full_{};
    bool clipped_{};
    size_t nodes_{};
    size_t seen_{};
    size_t depth_{};   // text boxes open
    std::array<size_t, 1001> histogram_{};
    NodePtr rtf_;
    std::vector<Frame> frames_;
};
}
