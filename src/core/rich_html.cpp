#include "rich_dom.h"

// Placeholder parser, to be replaced by the real one: the whole input becomes a single paragraph of text.
namespace eve::rich {
std::wstring decodeEntities(std::wstring_view text) { return std::wstring(text); }

Result<Tree> parseHtml(Bytes bytes) {
    if (bytes.size() > kMaxInput) bytes = bytes.first(kMaxInput);
    const auto utf8 = chars(bytes);
    std::wstring text(utf8.size(), L'\0');
    const int n = utf8.empty() ? 0 : MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                                         text.data(), static_cast<int>(text.size()));
    text.resize(static_cast<size_t>(std::max(n, 0)));
    Tree tree;
    tree.root = makeElement("#document");
    tree.root->add(makeElement("p")).add(makeText(std::move(text)));
    return tree;
}
}
