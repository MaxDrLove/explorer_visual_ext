#pragma once
#include "cont_common.h"

#if ENABLE_EXTRA_CODECS
// Flat view of a small XML document (PDN header, CorelDRAW metadata): elements in document order with their local
// names, attributes and own text. DTDs are refused and the depth and element count are bounded.
namespace eve::cont {
struct XmlElement {
    static constexpr size_t none = static_cast<size_t>(-1);
    std::wstring name;                                              // local name, prefix removed
    std::vector<std::pair<std::wstring, std::wstring>> attributes;  // local names; namespace declarations left out
    std::wstring text;                                              // own character data, trimmed
    size_t parent = none;
    [[nodiscard]] const std::wstring* attribute(std::wstring_view key) const noexcept;
};
struct XmlDocument {
    std::vector<XmlElement> elements;
    bool complete = true;     // false: malformed or cut input; what was read before is kept
    // First element with this local name, or null.
    [[nodiscard]] const XmlElement* find(std::wstring_view name) const noexcept;
    // Text of the first element with this local name that has any; empty when absent.
    [[nodiscard]] std::wstring text(std::wstring_view name) const;
    // Text of the rdf:li entries (Seq, Bag or Alt) of the first element with this local name.
    [[nodiscard]] std::vector<std::wstring> items(std::wstring_view name) const;
};
[[nodiscard]] XmlDocument parseXml(Bytes bytes, size_t maxElements = 4096);
}
#endif
