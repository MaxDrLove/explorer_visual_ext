#pragma once
#include <algorithm>
#include <cstdint>
#include <string_view>
#include <vector>

// The control words the RTF reader (rich_rtf.cpp) knows. Every other word is ignored, and the group of an unknown word
// that follows "\*" is skipped.
namespace eve::rich::rtf {
enum class Op : uint8_t {
    Nothing,    // known, no effect (keeps a "\*" group from being skipped, or marks a group that is simply transparent)
    Skip,       // a destination whose content is not document text: the rest of the group is skipped
    // breaks and characters
    Par, Line, Tab, Page, Sect, SbkNone, Cell, Row, NestCell, NestRow, Char, FootnoteMark, Uc, U, Bin,
    // document settings
    CodePage, AnsiCpg, Deff,
    // destinations
    FontTbl, ColorTbl, StyleSheet, Info, Title, ListTable, ListOverrides, List, ListLevel, ListOverride, LevelText,
    ListText, Field, FldInst, FldRslt, Pict, ShpTxt, Sp, Sn, Sv, Bkmk, Upr, Ud,
    // what the tables of the header hold
    FontFamily, FontCharset, Red, Green, Blue, BasedOn, ParaStyle, CharStyle, OtherStyle, ListId, LevelNfc, LevelStart,
    // pictures
    PictKind, PictW, PictH, PictGoalW, PictGoalH, PictScaleX, PictScaleY, PictBits, PictPlanes, PictRow,
    // table rows and cells
    RowDefine, RowGap, RowLeft, RowHeader, CellEdge, CellMerge, CellVMerge, CellAlign, CellBorderSide, RowBorderSide,
    CellShadeBack, CellShadeFore, CellShadePercent,
    // formatting that a style can hold (kFormat)
    Plain, Bold, Italic, Underline, Strike, Hidden, Caps, SmallCaps, Script, Raise, Lower, Font, FontSize, Color, Highlight,
    Spread, SpreadTw, ComplexFont, ComplexSize, Rtl, Pard, Align, Left, Right, First, Before, After, LineSpace, LineMult,
    PageBefore, RtlPar, ListRef, Level, BorderSide, BorderStyle, BorderWidth, BorderColor, ShadeBack, ShadeFore,
    ShadePercent,
};

inline constexpr uint8_t kFormat = 1;   // character or paragraph formatting: a style can hold it and replay it
inline constexpr uint8_t kArg = 2;      // the value is the table's, whatever parameter the word has
inline constexpr uint8_t kToggle = 4;   // without a parameter the value is 1 (on); 0 is off
inline constexpr uint8_t kInline = 8;   // the word changes nothing that pending text depends on

struct Word {
    std::string_view name;
    Op op{};
    uint8_t flags{};
    int16_t arg{};
};

namespace detail {
constexpr Word w(std::string_view name, Op op, uint8_t flags = 0, int16_t arg = 0) { return {name, op, flags, arg}; }

inline constexpr Word kWords[] = {
    w("par", Op::Par), w("line", Op::Line), w("lbr", Op::Line), w("tab", Op::Tab), w("page", Op::Page),
    w("sect", Op::Sect), w("sbknone", Op::SbkNone), w("cell", Op::Cell), w("row", Op::Row),
    w("nestcell", Op::NestCell), w("nestrow", Op::NestRow),
    w("emdash", Op::Char, kArg | kInline, 0x2014), w("endash", Op::Char, kArg | kInline, 0x2013),
    w("emspace", Op::Char, kArg | kInline, 0x2003), w("enspace", Op::Char, kArg | kInline, 0x2002),
    w("qmspace", Op::Char, kArg | kInline, 0x2005), w("bullet", Op::Char, kArg | kInline, 0x2022),
    w("lquote", Op::Char, kArg | kInline, 0x2018), w("rquote", Op::Char, kArg | kInline, 0x2019),
    w("ldblquote", Op::Char, kArg | kInline, 0x201C), w("rdblquote", Op::Char, kArg | kInline, 0x201D),
    w("ltrmark", Op::Char, kArg | kInline, 0x200E), w("rtlmark", Op::Char, kArg | kInline, 0x200F),
    w("zwj", Op::Char, kArg | kInline, 0x200D), w("zwnj", Op::Char, kArg | kInline, 0x200C),
    w("chftn", Op::FootnoteMark, kInline), w("uc", Op::Uc, kInline), w("u", Op::U, kInline), w("bin", Op::Bin, kInline),

    w("ansi", Op::CodePage, kArg | kInline, 1252), w("mac", Op::CodePage, kArg | kInline, 10000),
    w("pc", Op::CodePage, kArg | kInline, 437), w("pca", Op::CodePage, kArg | kInline, 850),
    w("ansicpg", Op::AnsiCpg, kInline), w("deff", Op::Deff),

    w("fonttbl", Op::FontTbl), w("colortbl", Op::ColorTbl), w("stylesheet", Op::StyleSheet), w("info", Op::Info),
    w("title", Op::Title), w("listtable", Op::ListTable), w("listoverridetable", Op::ListOverrides),
    w("list", Op::List), w("listlevel", Op::ListLevel), w("listoverride", Op::ListOverride),
    w("leveltext", Op::LevelText), w("listtext", Op::ListText), w("pntext", Op::ListText),
    w("field", Op::Field), w("fldinst", Op::FldInst), w("fldrslt", Op::FldRslt), w("pict", Op::Pict),
    w("shp", Op::Nothing, kInline), w("shpinst", Op::Nothing, kInline), w("shppict", Op::Nothing, kInline),
    w("shptxt", Op::ShpTxt), w("sp", Op::Sp, kInline), w("sn", Op::Sn), w("sv", Op::Sv),
    w("result", Op::Nothing, kInline), w("object", Op::Nothing, kInline), w("bkmkstart", Op::Bkmk),
    w("upr", Op::Upr), w("ud", Op::Ud),

    // destinations that are not the text of the document
    w("header", Op::Skip), w("headerl", Op::Skip), w("headerr", Op::Skip), w("headerf", Op::Skip),
    w("footer", Op::Skip), w("footerl", Op::Skip), w("footerr", Op::Skip), w("footerf", Op::Skip),
    w("footnote", Op::Skip), w("annotation", Op::Skip), w("nonshppict", Op::Skip), w("shprslt", Op::Skip),
    w("mmath", Op::Skip), w("nonesttables", Op::Skip), w("objdata", Op::Skip), w("private", Op::Skip),
    w("xe", Op::Skip), w("txe", Op::Skip), w("rxe", Op::Skip), w("tc", Op::Skip), w("tcn", Op::Skip),
    w("fontemb", Op::Skip), w("fontfile", Op::Skip), w("mailmerge", Op::Skip), w("datafield", Op::Skip),
    w("nextfile", Op::Skip), w("pgdsctbl", Op::Skip), w("revtbl", Op::Skip), w("filetbl", Op::Skip),
    w("protusertbl", Op::Skip), w("fchars", Op::Skip), w("lchars", Op::Skip),

    w("fnil", Op::FontFamily, kArg, 0), w("froman", Op::FontFamily, kArg, 1), w("fswiss", Op::FontFamily, kArg, 2),
    w("fmodern", Op::FontFamily, kArg, 3), w("fscript", Op::FontFamily, kArg, 4), w("fdecor", Op::FontFamily, kArg, 5),
    w("ftech", Op::FontFamily, kArg, 6), w("fbidi", Op::FontFamily, kArg, 7), w("fcharset", Op::FontCharset),
    w("red", Op::Red), w("green", Op::Green), w("blue", Op::Blue),
    w("sbasedon", Op::BasedOn), w("s", Op::ParaStyle), w("cs", Op::CharStyle), w("ts", Op::OtherStyle),
    w("ds", Op::OtherStyle),
    w("listid", Op::ListId), w("levelnfc", Op::LevelNfc), w("levelnfcn", Op::LevelNfc),
    w("levelstartat", Op::LevelStart),

    w("pngblip", Op::PictKind, kArg | kInline, 1), w("jpegblip", Op::PictKind, kArg | kInline, 2),
    w("emfblip", Op::PictKind, kArg | kInline, 3), w("wmetafile", Op::PictKind, kArg | kInline, 3),
    w("macpict", Op::PictKind, kArg | kInline, 3), w("pmmetafile", Op::PictKind, kArg | kInline, 3),
    w("dibitmap", Op::PictKind, kArg | kInline, 4), w("wbitmap", Op::PictKind, kArg | kInline, 5),
    w("picw", Op::PictW, kInline), w("pich", Op::PictH, kInline), w("picwgoal", Op::PictGoalW, kInline),
    w("pichgoal", Op::PictGoalH, kInline), w("picscalex", Op::PictScaleX, kInline),
    w("picscaley", Op::PictScaleY, kInline), w("wbmbitspixel", Op::PictBits, kInline),
    w("wbmplanes", Op::PictPlanes, kInline), w("wbmwidthbytes", Op::PictRow, kInline),

    w("trowd", Op::RowDefine), w("trgaph", Op::RowGap), w("trleft", Op::RowLeft), w("trhdr", Op::RowHeader),
    w("cellx", Op::CellEdge), w("clmgf", Op::CellMerge, kArg, 1), w("clmrg", Op::CellMerge, kArg, 2),
    w("clvmgf", Op::CellVMerge, kArg, 1), w("clvmrg", Op::CellVMerge, kArg, 2),
    w("clvertalt", Op::CellAlign, kArg, 0), w("clvertalc", Op::CellAlign, kArg, 1), w("clvertalb", Op::CellAlign, kArg, 2),
    w("clbrdrt", Op::CellBorderSide, kArg, 1), w("clbrdrl", Op::CellBorderSide, kArg, 2),
    w("clbrdrb", Op::CellBorderSide, kArg, 4), w("clbrdrr", Op::CellBorderSide, kArg, 8),
    w("trbrdrt", Op::RowBorderSide, kArg, 1), w("trbrdrl", Op::RowBorderSide, kArg, 2),
    w("trbrdrb", Op::RowBorderSide, kArg, 4), w("trbrdrr", Op::RowBorderSide, kArg, 8),
    w("trbrdrh", Op::RowBorderSide, kArg, 16), w("trbrdrv", Op::RowBorderSide, kArg, 32),
    w("clcbpat", Op::CellShadeBack), w("clcfpat", Op::CellShadeFore), w("clshdng", Op::CellShadePercent),

    w("plain", Op::Plain, kFormat), w("b", Op::Bold, kFormat | kToggle), w("i", Op::Italic, kFormat | kToggle),
    w("ul", Op::Underline, kFormat | kToggle), w("uld", Op::Underline, kFormat | kToggle),
    w("uldash", Op::Underline, kFormat | kToggle), w("uldashd", Op::Underline, kFormat | kToggle),
    w("uldashdd", Op::Underline, kFormat | kToggle), w("uldb", Op::Underline, kFormat | kToggle),
    w("ulhwave", Op::Underline, kFormat | kToggle), w("ulldash", Op::Underline, kFormat | kToggle),
    w("ulth", Op::Underline, kFormat | kToggle), w("ulthd", Op::Underline, kFormat | kToggle),
    w("ulthdash", Op::Underline, kFormat | kToggle), w("ulthdashd", Op::Underline, kFormat | kToggle),
    w("ulthdashdd", Op::Underline, kFormat | kToggle), w("ulthldash", Op::Underline, kFormat | kToggle),
    w("ululdbwave", Op::Underline, kFormat | kToggle), w("ulw", Op::Underline, kFormat | kToggle),
    w("ulwave", Op::Underline, kFormat | kToggle), w("ulnone", Op::Underline, kFormat | kArg, 0),
    w("strike", Op::Strike, kFormat | kToggle), w("striked", Op::Strike, kFormat | kToggle),
    w("v", Op::Hidden, kFormat | kToggle), w("deleted", Op::Hidden, kFormat | kToggle),
    w("caps", Op::Caps, kFormat | kToggle), w("scaps", Op::SmallCaps, kFormat | kToggle),
    w("sub", Op::Script, kFormat | kArg, -1), w("super", Op::Script, kFormat | kArg, 1),
    w("nosupersub", Op::Script, kFormat | kArg, 0), w("up", Op::Raise, kFormat), w("dn", Op::Lower, kFormat),
    w("f", Op::Font, kFormat), w("fs", Op::FontSize, kFormat), w("cf", Op::Color, kFormat),
    w("highlight", Op::Highlight, kFormat), w("cb", Op::Highlight, kFormat), w("chcbpat", Op::Highlight, kFormat),
    w("expnd", Op::Spread, kFormat), w("expndtw", Op::SpreadTw, kFormat), w("af", Op::ComplexFont, kFormat),
    w("afs", Op::ComplexSize, kFormat), w("ltrch", Op::Rtl, kFormat | kArg, 0), w("rtlch", Op::Rtl, kFormat | kArg, 1),

    w("pard", Op::Pard, kFormat), w("ql", Op::Align, kFormat | kArg, 0), w("qc", Op::Align, kFormat | kArg, 1),
    w("qr", Op::Align, kFormat | kArg, 2), w("qj", Op::Align, kFormat | kArg, 3), w("qd", Op::Align, kFormat | kArg, 3),
    w("li", Op::Left, kFormat), w("ri", Op::Right, kFormat), w("fi", Op::First, kFormat),
    w("sb", Op::Before, kFormat), w("sa", Op::After, kFormat), w("sl", Op::LineSpace, kFormat),
    w("slmult", Op::LineMult, kFormat), w("pagebb", Op::PageBefore, kFormat | kToggle),
    w("rtlpar", Op::RtlPar, kFormat | kArg, 1), w("ltrpar", Op::RtlPar, kFormat | kArg, 0),
    w("ls", Op::ListRef, kFormat), w("ilvl", Op::Level, kFormat),
    w("brdrt", Op::BorderSide, kFormat | kArg, 1), w("brdrl", Op::BorderSide, kFormat | kArg, 2),
    w("brdrb", Op::BorderSide, kFormat | kArg, 4), w("brdrr", Op::BorderSide, kFormat | kArg, 8),
    w("box", Op::BorderSide, kFormat | kArg, 15), w("brdrbar", Op::BorderSide, kFormat | kArg, 0),
    w("brdrbtw", Op::BorderSide, kFormat | kArg, 0), w("brdrnil", Op::BorderStyle, kFormat | kArg, 0),
    w("brdrnone", Op::BorderStyle, kFormat | kArg, 0), w("brdrtbl", Op::BorderStyle, kFormat | kArg, 0),
    w("brdrs", Op::BorderStyle, kFormat | kArg, 1), w("brdrw", Op::BorderWidth, kFormat),
    w("brdrcf", Op::BorderColor, kFormat), w("brdrframe", Op::Nothing, kInline),
    w("brdrsh", Op::Nothing, kInline), w("brdrsp", Op::Nothing, kInline),
    w("cbpat", Op::ShadeBack, kFormat), w("cfpat", Op::ShadeFore, kFormat), w("shading", Op::ShadePercent, kFormat),
};

inline const std::vector<Word>& sorted() {
    static const std::vector<Word> table = [] {
        std::vector<Word> t(std::begin(kWords), std::end(kWords));
        std::ranges::sort(t, {}, &Word::name);
        return t;
    }();
    return table;
}
}

// The word called `name`, or nullptr. Any "brdr..." word that is not listed is a border style ("brdrdb", "brdrdot", ...).
[[nodiscard]] inline const Word* findWord(std::string_view name) {
    const auto& table = detail::sorted();
    const auto it = std::ranges::lower_bound(table, name, {}, &Word::name);
    if (it != table.end() && it->name == name) return &*it;
    static constexpr Word kBorderStyle = detail::w("brdr", Op::BorderStyle, kFormat | kArg, 1);
    return name.starts_with("brdr") ? &kBorderStyle : nullptr;
}

// The same table, for the test that no word is listed twice.
[[nodiscard]] inline const std::vector<Word>& allWords() { return detail::sorted(); }
}
