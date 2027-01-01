#pragma once
#include "rich_dom.h"

// RTF reader of the rich document viewer (rich_rtf.cpp, helpers in rich_rtf_*.cpp): .rtf bytes -> Tree, in the HTML
// vocabulary of rich_dom.h, so the same renderer draws it. Input is RTF 1.9 as written by Word, WordPad, LibreOffice,
// Pages, Google Docs and mail clients (7-bit ASCII with escapes; leading junk before "{\rtf", a missing final brace,
// stray braces and CR/LF anywhere are tolerated; input without "{\rtf" in its first KiB is refused).
//
// Everything is wrapped in one <div class="rtf">. A paragraph is a <p> (an empty one holds a <br>) with margin-top and
// margin-bottom always, and text-align, margin-left/right, text-indent, line-height, border-*, padding, background-color
// and dir when the paragraph has them. Character formatting is <b> <i> <u> <s> <sub> <sup> around one <span style>
// (font-family, font-size in em relative to the dominant body size, color, background-color, letter-spacing,
// text-transform, font-variant, and dir). A tab is an inline-block <span> 32 px wide; a list label is an inline-block
// <span> at the start of a hanging-indent <p>; runs of blanks keep their width with no-break spaces; page and section
// breaks are <hr>. A field is its result text, a hyperlink is <a href>, a bookmark an empty <a id>. A picture is
// <img src="data:image/..." width height style="max-width:100%;height:auto"> (PNG, JPEG, DIB and 24/32-bit bitmaps as
// BMP); anything else (metafiles, damaged or oversized data) is a muted "[image]" <span>. A table is table >
// thead/tbody > tr > th/td with colspan/rowspan, borders, shading and vertical alignment in the cell's style. A shape's
// text box is a <div> with a 1 px border.
//
// Fonts, colours, styles, list definitions and code pages (\ansicpg, \fcharset, DBCS, \u with \uc) are resolved while
// reading; symbol-font bullets become Unicode. The input is hostile: at most kMaxRtfInput bytes are read
// (Tree::truncated says when the rest was ignored), output is capped by kMaxNodes, nothing recurses, destinations that
// are not document text are skipped without being parsed, every scan is linear, and a file whose structure is too
// damaged to yield any text falls back to its plain words. Headers, footers, footnotes, comments and metafile pictures
// are not rendered; Tree::title is the \info title.
namespace eve::rich {
inline constexpr size_t kMaxRtfInput = 8 * MiB;   // pictures make RTF files large; the rest is ignored

[[nodiscard]] Result<Tree> parseRtf(Bytes bytes);
}
