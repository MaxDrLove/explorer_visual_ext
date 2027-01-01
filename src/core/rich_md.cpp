#include "rich_dom.h"

// Placeholder parser, to be replaced by the real one: the whole input becomes a single paragraph of text.
namespace eve::rich {
Result<Tree> parseMarkdown(Bytes bytes) { return parseHtml(bytes); }
}
