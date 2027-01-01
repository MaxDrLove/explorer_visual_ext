#include "folder_list.h"
#include <atomic>
#include <mutex>
#include <shlwapi.h>

namespace eve::dirlist {
namespace {
using Clock = std::chrono::steady_clock;
constexpr size_t kSlots = 4;

uint64_t ticks(const FILETIME& time) noexcept {
    return (uint64_t(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

// The path in the form the file APIs accept at any length: fully qualified and, when it is long, prefixed.
std::wstring extended(const std::wstring& folder) {
    const DWORD needed = GetFullPathNameW(folder.c_str(), 0, nullptr, nullptr);
    if (!needed) return folder;
    std::wstring full(needed, L'\0');
    const DWORD written = GetFullPathNameW(folder.c_str(), needed, full.data(), nullptr);
    if (!written || written >= needed) return folder;
    full.resize(written);
    if (full.starts_with(LR"(\\?\)") || full.starts_with(LR"(\\.\)")) return full;
    if (full.starts_with(LR"(\\)")) return LR"(\\?\UNC)" + full.substr(1);   // \\server\share -> \\?\UNC\server\share
    return LR"(\\?\)" + full;
}

struct Target {
    std::wstring folder;   // never ends with a separator, except the root of a drive
    uint64_t stamp{};      // the folder's last write time when it was resolved
};
Result<Target> resolve(std::wstring_view path) {
    if (path.empty() || path.find(L'\0') != path.npos) return fail("Invalid folder path", E_INVALIDARG);
    std::wstring folder(path);
    while (folder.size() > 1 && (folder.back() == L'\\' || folder.back() == L'/')) folder.pop_back();
    if (folder.back() == L':') folder += L'\\';   // "C:" alone would be the current directory of that drive
    if (folder.size() + 2 >= MAX_PATH && !folder.starts_with(LR"(\\?\)")) folder = extended(folder);
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!GetFileAttributesExW(folder.c_str(), GetFileExInfoStandard, &info)) {
        auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND) error = ERROR_PATH_NOT_FOUND;
        return fail("Cannot open the folder", HRESULT_FROM_WIN32(error));
    }
    if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return fail("Not a folder", HRESULT_FROM_WIN32(ERROR_DIRECTORY));
    return Target{std::move(folder), ticks(info.ftLastWriteTime)};
}

Result<Listing> scan(const Target& target, const Settings& options) {
    const auto deadline = Clock::now() + options.limits.budget;
    const auto pattern = target.folder + (target.folder.ends_with(L'\\') ? L"*" : L"\\*");
    WIN32_FIND_DATAW data;
    wil::unique_hfind find(FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr,
                                            FIND_FIRST_EX_LARGE_FETCH));
    Listing listing;
    if (!find) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND) return listing;   // the root of a drive has no "." entry and may be empty
        return fail("Cannot list the folder", HRESULT_FROM_WIN32(error));
    }
    std::vector<Entry> folders, files;
    const size_t limit = options.limits.entries;
    const auto admit = [&](const WIN32_FIND_DATAW& item) {
        const std::wstring_view name(item.cFileName);
        if (name == L"." || name == L"..") return;
        const DWORD attributes = item.dwFileAttributes;
        constexpr DWORD protectedSystem = FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM;
        if ((attributes & FILE_ATTRIBUTE_HIDDEN) && !options.visibility.hidden) return;
        if ((attributes & protectedSystem) == protectedSystem && !options.visibility.system) return;
        const bool folder = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const uint64_t size = folder ? 0 : (uint64_t(item.nFileSizeHigh) << 32) | item.nFileSizeLow;
        if (folder) {
            ++listing.folders;
        } else {
            ++listing.files;
            listing.bytes = size > UINT64_MAX - listing.bytes ? UINT64_MAX : listing.bytes + size;
        }
        if (folders.size() + files.size() >= limit) {
            // Folders outrank files: one that arrives when the list is full takes the place of the last stored file.
            if (!folder || files.empty()) {
                ++listing.omitted;
                return;
            }
            files.pop_back();
            ++listing.omitted;
        }
        (folder ? folders : files).push_back({std::wstring(name), size, ticks(item.ftLastWriteTime), attributes,
                                              (attributes & FILE_ATTRIBUTE_REPARSE_POINT) ? item.dwReserved0 : DWORD{}});
    };
    for (size_t seen = 1;; ++seen) {
        admit(data);
        if ((seen & 63) == 0 && Clock::now() >= deadline) {
            listing.incomplete = true;
            break;
        }
        if (!FindNextFileW(find.get(), &data)) {
            listing.incomplete = GetLastError() != ERROR_NO_MORE_FILES;
            break;
        }
    }
    const auto natural = [](const Entry& a, const Entry& b) {
        if (const int order = StrCmpLogicalW(a.name.c_str(), b.name.c_str())) return order < 0;
        return a.name < b.name;
    };
    // A merge sort never leaves its range, even if the system comparison were not a strict weak ordering.
    std::stable_sort(folders.begin(), folders.end(), natural);
    std::stable_sort(files.begin(), files.end(), natural);
    listing.entries = std::move(folders);
    listing.entries.insert(listing.entries.end(), std::make_move_iterator(files.begin()),
                           std::make_move_iterator(files.end()));
    return listing;
}

struct Slot {
    std::wstring folder;
    Visibility visibility;
    size_t entries{};
    uint64_t stamp{};
    Clock::time_point taken;
    uint64_t used{};
    std::shared_ptr<const Listing> listing;
    [[nodiscard]] bool matches(const std::wstring& other, const Settings& options) const {
        return visibility == options.visibility && entries == options.limits.entries &&
               CompareStringOrdinal(folder.c_str(), static_cast<int>(folder.size()), other.c_str(),
                                    static_cast<int>(other.size()), TRUE) == CSTR_EQUAL;
    }
};
// Process-wide and deliberately never destroyed: a preview thread may still be running while the DLL detaches.
struct Cache {
    std::mutex lock;
    std::vector<Slot> slots;
    uint64_t tick{};
    std::atomic<size_t> scans{};
};
Cache& cache() {
    static Cache* const instance = new Cache;
    return *instance;
}
struct Overrides {
    std::mutex lock;
    std::optional<Settings> value;
};
Overrides& overrides() {
    static Overrides* const instance = new Overrides;
    return *instance;
}
}

Visibility explorerVisibility() noexcept {
    const auto read = [](const wchar_t* name, DWORD fallback) noexcept {
        DWORD value = fallback, size = sizeof(value);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced", name,
                         RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
            return fallback;
        return value;
    };
    return {read(L"Hidden", 2) == 1, read(L"ShowSuperHidden", 0) == 1};
}

Settings settings() {
    {
        auto& replaced = overrides();
        std::scoped_lock lock(replaced.lock);
        if (replaced.value) return *replaced.value;
    }
    return {explorerVisibility(), Limits{}};
}
void overrideSettings(std::optional<Settings> replacement) {
    auto& replaced = overrides();
    std::scoped_lock lock(replaced.lock);
    replaced.value = replacement;
}

Result<Listing> enumerate(std::wstring_view path, const Settings& options) {
    auto target = resolve(path);
    if (!target) return std::unexpected(target.error());
    return scan(*target, options);
}

Result<std::shared_ptr<const Listing>> cached(std::wstring_view path, const Settings& options,
                                              std::chrono::milliseconds lifetime) {
    auto target = resolve(path);
    if (!target) return std::unexpected(target.error());
    auto& store = cache();
    {
        std::scoped_lock lock(store.lock);
        const auto now = Clock::now();
        for (auto& slot : store.slots)
            if (slot.matches(target->folder, options) && slot.stamp == target->stamp && now - slot.taken < lifetime) {
                slot.used = ++store.tick;
                return slot.listing;
            }
    }
    auto scanned = scan(*target, options);   // outside the lock: a slow folder must not block the others
    if (!scanned) return std::unexpected(scanned.error());
    ++store.scans;
    auto listing = std::make_shared<const Listing>(std::move(*scanned));
    std::scoped_lock lock(store.lock);
    std::erase_if(store.slots, [&](const Slot& slot) { return slot.matches(target->folder, options); });
    if (store.slots.size() >= kSlots)
        store.slots.erase(std::ranges::min_element(store.slots, {}, &Slot::used));
    store.slots.push_back({target->folder, options.visibility, options.limits.entries, target->stamp, Clock::now(),
                           ++store.tick, listing});
    return listing;
}

size_t scans() { return cache().scans; }
void forgetAll() {
    auto& store = cache();
    std::scoped_lock lock(store.lock);
    store.slots.clear();
}
}
