#include "cont_xml.h"
#include "graphics.h"

#if ENABLE_EXTRA_CODECS
namespace eve::cont {
namespace {
constexpr size_t maxText = 64 * KiB, maxAttribute = 8 * MiB, maxAttributes = 64;

std::wstring trimmed(std::wstring_view text) {
    constexpr std::wstring_view blank = L" \t\r\n";
    const auto first = text.find_first_not_of(blank);
    if (first == text.npos) return {};
    return std::wstring(text.substr(first, text.find_last_not_of(blank) - first + 1));
}
}

const std::wstring* XmlElement::attribute(std::wstring_view key) const noexcept {
    for (const auto& [label, value] : attributes)
        if (label == key) return &value;
    return nullptr;
}

const XmlElement* XmlDocument::find(std::wstring_view name) const noexcept {
    for (const auto& element : elements)
        if (element.name == name) return &element;
    return nullptr;
}

std::wstring XmlDocument::text(std::wstring_view name) const {
    for (const auto& element : elements)
        if (element.name == name && !element.text.empty()) return element.text;
    return {};
}

std::vector<std::wstring> XmlDocument::items(std::wstring_view name) const {
    std::vector<std::wstring> out;
    for (size_t owner = 0; owner < elements.size() && out.empty(); ++owner) {
        if (elements[owner].name != name) continue;
        for (const auto& item : elements) {
            if (item.name != L"li" || item.text.empty() || item.parent == XmlElement::none) continue;
            const auto& list = elements[item.parent];
            if (list.parent == owner && (list.name == L"Seq" || list.name == L"Bag" || list.name == L"Alt"))
                out.push_back(item.text);
        }
        break;
    }
    return out;
}

XmlDocument parseXml(Bytes bytes, size_t maxElements) {
    XmlDocument out;
    auto xml = xmlReader(bytes);
    std::vector<size_t> open;
    XmlNodeType type{};
    HRESULT hr{};
    while ((hr = xml->Read(&type)) == S_OK) {
        if (type == XmlNodeType_Element) {
            if (out.elements.size() >= maxElements) {
                out.complete = false;
                break;
            }
            XmlElement element;
            const wchar_t* text{};
            UINT length{};
            THROW_IF_FAILED(xml->GetLocalName(&text, &length));
            element.name.assign(text, length);
            element.parent = open.empty() ? XmlElement::none : open.back();
            const BOOL empty = xml->IsEmptyElement();
            for (hr = xml->MoveToFirstAttribute(); hr == S_OK && element.attributes.size() < maxAttributes;
                 hr = xml->MoveToNextAttribute()) {
                const wchar_t* prefix{};
                UINT prefixLength{};
                THROW_IF_FAILED(xml->GetPrefix(&prefix, &prefixLength));
                THROW_IF_FAILED(xml->GetLocalName(&text, &length));
                const std::wstring_view key(text, length);
                if (key == L"xmlns" || std::wstring_view(prefix, prefixLength) == L"xmlns") continue;
                std::wstring name(key);
                THROW_IF_FAILED(xml->GetValue(&text, &length));
                if (length > maxAttribute) continue;
                element.attributes.emplace_back(std::move(name), std::wstring(text, length));
            }
            if (FAILED(hr)) {
                out.complete = false;
                break;
            }
            THROW_IF_FAILED(xml->MoveToElement());
            out.elements.push_back(std::move(element));
            if (!empty) open.push_back(out.elements.size() - 1);
        } else if (type == XmlNodeType_EndElement) {
            if (!open.empty()) open.pop_back();
        } else if ((type == XmlNodeType_Text || type == XmlNodeType_CDATA) && !open.empty()) {
            const wchar_t* text{};
            UINT length{};
            THROW_IF_FAILED(xml->GetValue(&text, &length));
            auto& own = out.elements[open.back()].text;
            if (own.size() < maxText) own.append(text, std::min<size_t>(length, maxText - own.size()));
        }
    }
    if (FAILED(hr)) out.complete = false;
    for (auto& element : out.elements) element.text = trimmed(element.text);
    return out;
}
}
#endif
