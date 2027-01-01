#pragma once
#include "rich_dom.h"

namespace eve::rich {
// Wraps an already parsed tree the way RichDocumentHandler keeps it in Document::cache. Storing the result in
// `Document::cache` makes the handler render that tree (with its own layout, theme and scrolling code) instead of parsing
// the document's bytes, which lets tests feed it hand-built trees.
[[nodiscard]] std::shared_ptr<void> documentCache(Tree tree, bool markdown);

// The text of a parsed document as a reader sees it (rich_plain.cpp), with CR LF line ends: block elements on their own
// lines, paragraphs and headings apart by a blank line, list items with their bullet or number, table cells separated by
// tabs, preformatted text verbatim, images as their alternative text. At most `limit` characters; `cut` reports that more
// text was left out.
[[nodiscard]] std::wstring plainText(const Node& root, size_t limit, bool& cut);
}
