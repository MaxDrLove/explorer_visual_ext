#pragma once
#include "rich_rtf_build.h"
#include "rich_rtf_words.h"
#include <unordered_map>

// The lexer and interpreter of the RTF reader (rich_rtf.cpp drives it): one pass over the bytes with an explicit stack of
// group states, reporting what it meets to a Builder. Nothing here recurses, so nesting costs memory and never stack, and
// every scan moves forward only, so the time is linear in the input however the groups are nested.
namespace eve::rich::rtf {
inline constexpr size_t kMaxImageBytes = 4 * MiB;   // the binary data of one picture; a larger one is a placeholder

// Text that goes into the tree: no control characters, no unpaired surrogates.
void cleanText(std::wstring& text);

// What the text of a group is. A destination word changes it; the groups inside inherit it.
enum class Dest : uint8_t {
    body,
    fontTable, font, colorTable, styleSheet, style, info, title,
    listTable, list, listLevel, levelText, overrides, override_,
    marker,       // \listtext, \pntext: the label Word computed for a list paragraph
    fieldInst,
    bookmark,
    shapeName,    // \sn: the name of a shape property
    picture,
};
enum class Hook : uint8_t { none, field, result, box };   // what ends with the group besides its destination
enum class Target : uint8_t { none, paragraph, cell, row };   // whose border the \brdr... words describe

struct Group {
    CharFormat cf;
    ParaFormat pf;
    Dest dest{Dest::body};
    Hook hook{Hook::none};
    Target target{Target::none};
    uint8_t sides{};      // the border sides selected by \brdrt... (bit 0 top, 1 left, 2 bottom, 3 right, 4 and 5 inside)
    uint8_t uc{1};        // \uc: the characters after a \u that are its fallback
    bool owner{};         // the destination of this group was named in this group, not inherited from the parent
    bool ownsLink{};      // this group opened the hyperlink being read
    bool suppress{};      // inside \upr: the ANSI twin of a Unicode destination
};

class Reader {
public:
    Reader(std::span<const uint8_t> input, Resources& resources, Builder& builder, bool counting);
    void run();
    [[nodiscard]] const std::wstring& title() const noexcept { return title_; }

private:
    struct StyleDef {
        std::vector<std::pair<Op, int>> tokens;   // the formatting words of the style, replayed where it is used
        int basedOn{-1};
    };
    struct StyleBuild {
        int kind{};          // 0 paragraph, 1 character, 2 anything else (ignored)
        int number{};
        StyleDef def;
    };
    struct FontBuild {
        bool active{};
        int number{-1};
        int family{};
        int charset{-1};
        std::wstring name;
    };
    struct ColorBuild {
        int red{}, green{}, blue{};
        bool seen{};
    };
    struct ListLevel {
        int nfc{};
        int start{1};
        std::wstring text;   // the level's template: characters, and 0-8 for "the number of that level"
    };
    struct ListDef {
        std::array<ListLevel, 9> levels;
    };
    struct Field {
        std::wstring href;
    };
    struct Picture {
        int kind{};          // 1 png, 2 jpeg, 3 metafile, 4 dib, 5 wbitmap; 0 unknown
        int width{}, height{};
        int goalWidth{}, goalHeight{};
        int scaleX{100}, scaleY{100};
        int bits{}, planes{1}, rowBytes{};
        std::vector<uint8_t> data;
        int nibble{-1};
        bool bad{};          // something that is not hex digits among the data
        bool tooBig{};
    };
    struct Saved {           // the reader state of the paragraph that a text box interrupts
        RowDef rowDef;
        bool rowOpen{};
        bool paraOpen{};
        bool markerSeen{};
    };
    using Counters = std::array<int, 9>;

    // read.cpp: groups, tokens, text
    void open();
    void close();
    void control();
    void star();
    void word(bool starred);
    void hexByte();
    void literals();
    void skipGroup();
    void skipHere();
    void closeGroup();
    void finish();
    [[nodiscard]] static bool takesText(const Group& group) noexcept;
    [[nodiscard]] int pageOf(const Group& group);
    [[nodiscard]] const Font* fontOf(const Group& group);
    void emit(int page, uint8_t byte);
    void putChar(wchar_t c);
    void symbolChar(wchar_t c);
    void flush();
    void unicode(Group& group, bool has, int value);
    void binary(int count);

    // read.cpp: what the words mean
    void dispatch(const Word& word, int value, bool has);
    void formatWord(Group& group, Op op, int value);
    void applyFormat(Group& group, Op op, int value);
    void border(Group& group, Op op, int value);
    void replay(const std::unordered_map<int, StyleDef>& styles, int number, Group& group);
    void recover(bool paragraphWord);
    void tab();
    void paragraph();
    void cell();
    void row();
    void pageBreak(bool section);
    void synthesizeMarker(const Group& group);
    bool begin(const ParaFormat& format);
    void ensureRow(const ParaFormat& format);
    void resetParagraph();

    // rich_rtf_dest.cpp: destinations, tables of the header, fields, pictures
    void destination(Group& group, const Word& word, int value);
    void tableWord(Group& group, const Word& word, int value);
    void commit(Group& group);
    void beginFont(int number);
    void fontText();
    void commitFont();
    void colorText();
    void commitColor();
    void commitStyle();
    void commitMarker(const Group& group);
    void commitLevelText();
    void commitList();
    void commitOverride();
    void commitBookmark();
    void commitInstruction();
    void commitPicture(const Group& group);
    void openResult(Group& group);
    void pictureData();
    [[nodiscard]] std::wstring listLabel(const ParaFormat& format);

    // input
    const uint8_t* data_;
    size_t size_;
    size_t pos_{};
    Resources& res_;
    Builder& out_;
    const bool counting_;

    // the stack of group states; element 0 is the state outside any group
    std::vector<Group> st_;
    std::wstring text_;              // decoded text not yet reported: it all has the state of the innermost group
    ByteDecoder decoder_;
    int docCodePage_{1252};
    bool codePageNamed_{};           // \ansicpg was read: \ansi does not override it
    unsigned skip_{};                // fallback characters of the last \u that are still to be dropped
    int footnotes_{};

    // paragraph and table being read
    bool paraOpen_{};
    bool markerSeen_{};
    std::wstring lead_;              // the first characters of the paragraph: a label that is already written out
    bool rowOpen_{};
    RowDef rowDef_;
    std::vector<Saved> saved_;

    // the current font, remembered while the tables do not change
    const Font* fontCache_{};
    int fontKey_{-2};
    unsigned fontsGen_{1};
    unsigned fontCacheGen_{};

    // header tables
    FontBuild font_;
    ColorBuild color_;
    StyleBuild style_;
    std::unordered_map<int, StyleDef> paraStyles_, charStyles_;
    size_t replayBudget_;
    std::unordered_map<int, ListDef> lists_;         // by \listid
    std::unordered_map<int, int> overrides_;         // \ls -> \listid
    std::unordered_map<int, Counters> counters_;     // by \ls
    ListDef listDef_;
    int listId_{-1};
    int levelIndex_{-1};
    int overrideList_{-1};
    int overrideLs_{-1};

    // small destinations
    std::wstring title_;
    std::wstring titleText_;
    std::wstring markerText_;
    std::wstring levelText_;
    std::wstring instruction_;
    std::wstring nameText_;
    std::wstring shapeName_;
    size_t anchors_{};

    std::vector<Field> fields_;
    bool inLink_{};

    Picture picture_;
    size_t imageBytes_{};
};
}
