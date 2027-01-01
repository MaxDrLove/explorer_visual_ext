#pragma once
#include "rich_dom.h"

namespace eve::rich {
// Wraps an already parsed tree the way RichDocumentHandler keeps it in Document::cache. Storing the result in
// `Document::cache` makes the handler render that tree (with its own layout, theme and scrolling code) instead of parsing
// the document's bytes, which lets tests feed it hand-built trees.
[[nodiscard]] std::shared_ptr<void> documentCache(Tree tree, bool markdown);
}
