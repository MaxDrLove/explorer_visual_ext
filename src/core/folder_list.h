#pragma once
#include "core.h"
#include <chrono>
#include <optional>

// What the folder preview (folder_page.cpp) is made of: one directory enumerated with FindFirstFileExW, filtered the
// way Explorer filters, sorted with the folders first and kept for a few seconds so that scrolling never reads the disk
// again. Only the directory is enumerated: no file inside it is ever opened or examined.
namespace eve::dirlist {
struct Entry {
    std::wstring name;
    uint64_t size{};       // bytes of a file; 0 for a folder
    uint64_t modified{};   // FILETIME ticks (UTC); 0 when the file system gave none
    DWORD attributes{};
    DWORD reparseTag{};    // IO_REPARSE_TAG_* of a reparse point, otherwise 0
    [[nodiscard]] bool folder() const noexcept { return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0; }
    [[nodiscard]] bool hidden() const noexcept { return (attributes & FILE_ATTRIBUTE_HIDDEN) != 0; }
};

struct Listing {
    std::vector<Entry> entries;   // the stored entries: the folders first, then the files, each in natural order
    size_t folders{}, files{};    // every visible entry that was enumerated, stored or not
    uint64_t bytes{};             // total size of those files
    size_t omitted{};             // visible entries that are counted but not stored (over Limits::entries)
    bool incomplete{};            // the enumeration stopped early (time budget or I/O error): the counts are lower bounds
};

// Explorer's "Show hidden files" (Hidden == 1) and "Show protected operating system files" (ShowSuperHidden == 1).
struct Visibility {
    bool hidden{}, system{};
    [[nodiscard]] bool operator==(const Visibility&) const = default;
};
struct Limits {
    size_t entries = 20000;
    std::chrono::milliseconds budget{3000};
};
struct Settings {
    Visibility visibility;
    Limits limits;
};
// Reads HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\Advanced; silent when a value is missing.
[[nodiscard]] Visibility explorerVisibility() noexcept;
// What folderPage lists with: Explorer's own visibility and the default limits, unless a test replaced them.
[[nodiscard]] Settings settings();
void overrideSettings(std::optional<Settings> replacement);

// Lists the folder at `path`. Failures carry the HRESULT of the Win32 error (missing folder: ERROR_PATH_NOT_FOUND, a
// file: ERROR_DIRECTORY, no permission: ERROR_ACCESS_DENIED). An empty folder is a success.
[[nodiscard]] Result<Listing> enumerate(std::wstring_view path, const Settings& options);
// The same through a small process-wide cache (four folders). A listing is reused for `lifetime` and for as long as
// the folder's write time does not change, so scrolling a page never enumerates again.
[[nodiscard]] Result<std::shared_ptr<const Listing>> cached(
    std::wstring_view path, const Settings& options, std::chrono::milliseconds lifetime = std::chrono::seconds(10));
[[nodiscard]] size_t scans();   // enumerations performed by cached(), for tests
void forgetAll();

// ---- text -----------------------------------------------------------------------------------------------------
[[nodiscard]] std::wstring countText(uint64_t count, Language language);   // 12,345 (12 345 in French)
// "12 folders | 48 files | 3.2 MiB"; a "+" follows each figure when the listing is incomplete.
[[nodiscard]] std::wstring summaryText(const Listing& listing, Language language);
// "… 4,321 more items" for a listing that holds less than the folder does; empty when everything is listed.
[[nodiscard]] std::wstring moreText(const Listing& listing, Language language);
// "File folder", "Junction", or the registry's friendly name of the extension ("Text Document"); reads no file.
[[nodiscard]] std::wstring typeText(const Entry& entry, Language language);
[[nodiscard]] std::wstring dateText(uint64_t fileTime, const std::wstring& locale);   // short date and time, local
// Controls and bidirectional overrides become '?' so that a name cannot disguise itself; very long names are cut.
[[nodiscard]] std::wstring shownName(std::wstring_view name);
// The folder's own name; a drive or share root keeps its whole path.
[[nodiscard]] std::wstring folderTitle(std::wstring_view path);
// ".ext" of a file name as written (last dot onwards, at most 64 characters); empty when there is none.
[[nodiscard]] std::wstring_view dotExtension(std::wstring_view name) noexcept;

// ---- geometry -------------------------------------------------------------------------------------------------
// The page in pixels. Every figure is a whole number of pixels so that rules and stripes stay crisp.
struct Layout {
    UINT width{}, height{}, dpi{96};
    float scale{1};
    float margin{}, gap{}, glyph{};
    float headerHeight{}, columnHeight{}, rowHeight{}, footerHeight{};
    float listTop{}, listBottom{};
    size_t capacity{};               // whole rows between listTop and listBottom
    bool showType{}, showSize{}, showModified{};
    float nameLeft{}, nameRight{};   // the name text, after the glyph
    float typeLeft{}, typeRight{}, sizeLeft{}, sizeRight{}, modifiedLeft{}, modifiedRight{};
};
// `footer` reserves the strip under the list that says how many entries are not listed.
[[nodiscard]] Layout layoutOf(UINT width, UINT height, UINT dpi, bool footer) noexcept;
}
