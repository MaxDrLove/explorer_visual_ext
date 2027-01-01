#include "core.h"

namespace eve {
namespace {
bool startsWith(std::wstring_view text, std::wstring_view scheme) noexcept {
    return text.size() > scheme.size() && _wcsnicmp(text.data(), scheme.data(), scheme.size()) == 0;
}
bool containsNoCase(std::wstring_view text, std::wstring_view needle) noexcept {
    for (size_t i = 0; i + needle.size() <= text.size(); ++i)
        if (_wcsnicmp(text.data() + i, needle.data(), needle.size()) == 0) return true;
    return false;
}
}

bool isOpenableLink(std::wstring_view url) noexcept {
    if (url.empty() || url.size() > 2048) return false;
    for (const wchar_t c : url)
        if (c <= L' ' || (c >= 0x7F && c <= 0x9F) || c == L'\\' || c == 0x2028 || c == 0x2029) return false;
    if (startsWith(url, L"mailto:")) {
        // Some mail clients attach local files named in the query.
        const auto query = url.find(L'?');
        return query == url.npos || !containsNoCase(url.substr(query), L"attach");
    }
    const bool secure = startsWith(url, L"https://");
    if (!secure && !startsWith(url, L"http://")) return false;
    const auto authority = url.substr(secure ? 8 : 7);
    const auto host = authority.substr(0, authority.find_first_of(L"/?#"));
    // A host is required, and an address with a user name in front of it is not opened.
    return !host.empty() && !host.contains(L'@');
}
}
