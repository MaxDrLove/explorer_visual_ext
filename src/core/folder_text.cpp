#include "folder_list.h"
#include "tools.h"
#include <mutex>
#include <shlwapi.h>
#include <unordered_map>

namespace eve::dirlist {
namespace {
constexpr size_t kNameCap = 260, kExtensionCap = 64, kTypeNames = 512;

// Friendly type names by lower-case extension. The registry is read once per extension; an empty name means
// "none registered". Never destroyed, like the listing cache.
struct TypeNames {
    std::mutex lock;
    std::unordered_map<std::wstring, std::wstring> names;
};
TypeNames& typeNames() {
    static TypeNames* const instance = new TypeNames;
    return *instance;
}

std::wstring lowered(std::wstring_view text) {
    std::wstring out(text);
    if (!out.empty()) CharLowerBuffW(out.data(), static_cast<DWORD>(out.size()));
    return out;
}
std::wstring uppered(std::wstring_view text) {
    std::wstring out(text);
    if (!out.empty()) CharUpperBuffW(out.data(), static_cast<DWORD>(out.size()));
    return out;
}

std::wstring registeredName(std::wstring_view extension) {
    const auto key = lowered(extension);
    auto& store = typeNames();
    {
        std::scoped_lock lock(store.lock);
        if (const auto found = store.names.find(key); found != store.names.end()) return found->second;
    }
    wchar_t progId[256]{}, buffer[256]{};
    DWORD progIdSize = static_cast<DWORD>(std::size(progId)), size = static_cast<DWORD>(std::size(buffer));
    constexpr auto flags = static_cast<ASSOCF>(ASSOCF_NOTRUNCATE | ASSOCF_INIT_IGNOREUNKNOWN);
    std::wstring name;
    // Without a registered ProgID Windows would word the answer itself ("CPP File") in its own language.
    if (SUCCEEDED(AssocQueryStringW(flags, ASSOCSTR_PROGID, key.c_str(), nullptr, progId, &progIdSize)) &&
        SUCCEEDED(AssocQueryStringW(flags, ASSOCSTR_FRIENDLYDOCNAME, key.c_str(), nullptr, buffer, &size)))
        name = buffer;
    std::scoped_lock lock(store.lock);
    if (store.names.size() >= kTypeNames) store.names.clear();
    store.names[key] = name;
    return name;
}

bool hostile(wchar_t c) noexcept {
    return c < 0x20 || c == 0x7f || (c >= 0x80 && c <= 0x9f) || c == 0x061c || c == 0x200e || c == 0x200f ||
           (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069);
}
bool separator(wchar_t c) noexcept { return c == L'\\' || c == L'/'; }
}

std::wstring countText(uint64_t count, Language language) {
    auto text = std::to_wstring(count);
    const wchar_t grouping = language.french() ? L'\u00a0' : L',';
    for (size_t at = text.size(); at > 3;) {
        at -= 3;
        text.insert(at, 1, grouping);
    }
    return text;
}

std::wstring summaryText(const Listing& listing, Language language) {
    // The plural is French for 2 and more, English for anything but 1; an unfinished count is always a plural.
    const auto noun = [&](uint64_t count, std::wstring_view singular, std::wstring_view plural) {
        const bool many = listing.incomplete || (language.french() ? count >= 2 : count != 1);
        return language.text(many ? plural : singular);
    };
    const wchar_t* more = listing.incomplete ? L"+" : L"";
    std::wstring text = countText(listing.folders, language);
    text += more;
    text += L' ';
    text += noun(listing.folders, L"folder", L"folders");
    text += L" | ";
    text += countText(listing.files, language);
    text += more;
    text += L' ';
    text += noun(listing.files, L"file", L"files");
    text += L" | ";
    text += sizeText(listing.bytes, language);
    text += more;
    return text;
}

std::wstring moreText(const Listing& listing, Language language) {
    if (!listing.omitted && !listing.incomplete) return {};
    std::wstring text = L"\u2026 ";
    if (listing.omitted) {
        text += countText(listing.omitted, language);
        if (listing.incomplete) text += L'+';
        text += L' ';
    }
    text += language.text(L"more items");
    return text;
}

std::wstring typeText(const Entry& entry, Language language) {
    if (entry.folder()) {
        if (entry.reparseTag == IO_REPARSE_TAG_MOUNT_POINT) return std::wstring(language.text(L"Junction"));
        if (entry.reparseTag == IO_REPARSE_TAG_SYMLINK) return std::wstring(language.text(L"Symbolic link"));
        return std::wstring(language.text(L"File folder"));
    }
    const auto extension = dotExtension(entry.name);
    if (extension.empty()) return std::wstring(language.text(L"File"));
    if (auto registered = registeredName(extension); !registered.empty()) return registered;
    std::wstring pattern(language.text(L"{} File"));
    const auto at = pattern.find(L"{}");
    if (at == pattern.npos) return pattern;
    pattern.replace(at, 2, uppered(extension.substr(1)));
    return pattern;
}

std::wstring dateText(uint64_t fileTime, const std::wstring& locale) {
    if (!fileTime) return {};
    const FILETIME utc{static_cast<DWORD>(fileTime), static_cast<DWORD>(fileTime >> 32)};
    SYSTEMTIME universal{}, local{};
    if (!FileTimeToSystemTime(&utc, &universal) || !SystemTimeToTzSpecificLocalTime(nullptr, &universal, &local))
        return {};
    wchar_t date[80]{}, time[80]{};
    if (!GetDateFormatEx(locale.c_str(), DATE_SHORTDATE, &local, nullptr, date, static_cast<int>(std::size(date)),
                         nullptr))
        return {};
    if (!GetTimeFormatEx(locale.c_str(), TIME_NOSECONDS, &local, nullptr, time, static_cast<int>(std::size(time))))
        return date;
    return std::wstring(date) + L' ' + time;
}

std::wstring shownName(std::wstring_view name) {
    const auto text = name.substr(0, kNameCap);
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        const wchar_t c = text[i];
        const bool high = c >= 0xd800 && c <= 0xdbff, low = c >= 0xdc00 && c <= 0xdfff;
        if (high && i + 1 < text.size() && text[i + 1] >= 0xdc00 && text[i + 1] <= 0xdfff) {
            out += c;
            out += text[++i];
        } else {
            out += (hostile(c) || high || low) ? L'?' : c;
        }
    }
    return out;
}

std::wstring folderTitle(std::wstring_view path) {
    std::wstring plain(path);
    if (plain.starts_with(LR"(\\?\UNC\)")) plain = L"\\" + plain.substr(7);   // \\?\UNC\server\share -> \\server\share
    else if (plain.starts_with(LR"(\\?\)")) plain.erase(0, 4);
    while (plain.size() > 1 && separator(plain.back())) plain.pop_back();
    if (plain.size() == 2 && plain[1] == L':') return plain + L'\\';   // "C:" is the root of drive C
    if (plain.starts_with(LR"(\\)")) {
        // \\server and \\server\share have no name of their own; what follows a share is a folder like any other.
        const auto share = plain.find(L'\\', 2);
        if (share == plain.npos || plain.find(L'\\', share + 1) == plain.npos) return plain;
    }
    const auto cut = plain.find_last_of(L"\\/");
    if (cut == plain.npos) return plain;
    if (cut + 1 >= plain.size()) return plain;   // the root itself: "\"
    return plain.substr(cut + 1);
}

std::wstring_view dotExtension(std::wstring_view name) noexcept {
    const auto dot = name.rfind(L'.');
    if (dot == name.npos || dot + 1 == name.size()) return {};
    const auto extension = name.substr(dot);
    return extension.size() <= kExtensionCap ? extension : std::wstring_view{};
}
}
