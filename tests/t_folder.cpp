#include "harness.h"
#include "folder_list.h"
#include "folder_page.h"
#include <winioctl.h>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <optional>
#include <thread>

// The folder preview: the directory listing (folder_list.cpp), its texts (folder_text.cpp) and the page
// (folder_page.cpp). Every test builds its own folders under a scratch directory next to the test executable, which
// is removed when the test program ends.
namespace {
using namespace tests;
using namespace eve;
namespace fs = std::filesystem;
using Pixel = std::array<BYTE, 4>;   // B, G, R, A
using Names = std::vector<std::wstring>;

constexpr UINT kWhite = 0xffffff, kPanel = 0xf6f8fa, kRule = 0xd0d7de;
constexpr UINT kDarkPage = 0x0d1117, kDarkPanel = 0x161b22;

Pixel solid(UINT rgb) {
    return {static_cast<BYTE>(rgb), static_cast<BYTE>(rgb >> 8), static_cast<BYTE>(rgb >> 16), 255};
}
std::wstring extended(const fs::path& path) { return LR"(\\?\)" + path.wstring(); }

class Scratch {
    fs::path root_;
public:
    Scratch() {
        std::wstring module(MAX_PATH, L'\0');
        module.resize(GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size())));
        root_ = fs::path(module).parent_path() / std::format(L"eve-folder-test-{}", GetCurrentProcessId());
        std::error_code ignored;
        fs::remove_all(extended(root_), ignored);
        fs::create_directories(root_);
    }
    ~Scratch() {
        std::error_code ignored;
        fs::remove_all(extended(root_), ignored);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    [[nodiscard]] fs::path folder(std::wstring_view name) const {
        auto path = root_ / name;
        fs::create_directories(path);
        return path;
    }
};
Scratch& scratch() {
    static Scratch instance;
    return instance;
}

void makeFile(const fs::path& path, uint64_t size = 0, DWORD attributes = FILE_ATTRIBUTE_NORMAL,
              const FILETIME* modified = nullptr) {
    const DWORD access = (size ? GENERIC_WRITE : 0) | (modified ? FILE_WRITE_ATTRIBUTES : 0);   // none: no scan on close
    wil::unique_hfile file(CreateFileW(extended(path).c_str(), access, 0, nullptr, CREATE_NEW, attributes, nullptr));
    if (!file) throw std::runtime_error(std::format("cannot create a test file (error {})", GetLastError()));
    if (size) {
        if (size >= (1u << 20)) {   // big files stay sparse, so no disk space is spent on them
            DWORD returned = 0;
            DeviceIoControl(file.get(), FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr);
        }
        LARGE_INTEGER end{};
        end.QuadPart = static_cast<LONGLONG>(size);
        if (!SetFilePointerEx(file.get(), end, nullptr, FILE_BEGIN) || !SetEndOfFile(file.get()))
            throw std::runtime_error(std::format("cannot size a test file (error {})", GetLastError()));
    }
    if (modified && !SetFileTime(file.get(), nullptr, nullptr, modified))
        throw std::runtime_error(std::format("cannot date a test file (error {})", GetLastError()));
}
// Gives an existing file or folder a write time.
void touch(const fs::path& path, const FILETIME& modified) {
    wil::unique_hfile handle(CreateFileW(extended(path).c_str(), FILE_WRITE_ATTRIBUTES,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                         FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!handle || !SetFileTime(handle.get(), nullptr, nullptr, &modified))
        throw std::runtime_error(std::format("cannot date a test folder (error {})", GetLastError()));
}
FILETIME timeOf(int year, int month, int day, int hour = 10, int minute = 0) {
    const SYSTEMTIME at{static_cast<WORD>(year), static_cast<WORD>(month), 0, static_cast<WORD>(day),
                        static_cast<WORD>(hour), static_cast<WORD>(minute), 0, 0};
    FILETIME out{};
    if (!SystemTimeToFileTime(&at, &out)) throw std::runtime_error("invalid test date");
    return out;
}
void makeFiles(const fs::path& folder, int count, const wchar_t* prefix = L"f") {
    for (int i = 0; i < count; ++i) makeFile(folder / std::format(L"{}{:05}.txt", prefix, i));
}

Language english() { return take(Language::parse("en")); }
Language french() { return take(Language::parse("fr")); }
dirlist::Listing listed(const fs::path& folder, const dirlist::Settings& settings = {}) {
    return take(dirlist::enumerate(folder.wstring(), settings));
}
Names names(const dirlist::Listing& listing) {
    Names out;
    for (const auto& entry : listing.entries) out.push_back(entry.name);
    return out;
}
PreviewPage pageOf(const fs::path& folder, UINT width = 760, UINT height = 600, size_t first = 0, UINT dpi = 96) {
    return take(folderPage(folder.wstring(), english(), 0, Viewport{width, height, dpi}, first));
}
bool same(const Bitmap& a, const Bitmap& b) {
    return a.width == b.width && a.height == b.height &&
           std::memcmp(a.bits, b.bits, size_t(a.width) * a.height * 4) == 0;
}
uint64_t checksum(const Bitmap& image) {
    uint64_t hash = 1469598103934665603ull;
    for (size_t i = 0; i < size_t(image.width) * image.height * 4; ++i) hash = (hash ^ image.bits[i]) * 1099511628211ull;
    return hash;
}
// Whether anything in the rectangle differs from the background: text and glyphs are drawn over it.
bool inked(const Bitmap& image, float left, float top, float right, float bottom, const Pixel& background) {
    for (UINT y = static_cast<UINT>(top); y < static_cast<UINT>(bottom) && y < image.height; ++y)
        for (UINT x = static_cast<UINT>(left); x < static_cast<UINT>(right) && x < image.width; ++x)
            if (pixel(image, x, y) != background) return true;
    return false;
}

// Replaces the settings folderPage lists with (Explorer's registry values) for the life of the object.
struct Using {
    explicit Using(const dirlist::Settings& settings) {
        dirlist::overrideSettings(settings);
        dirlist::forgetAll();
    }
    ~Using() {
        dirlist::overrideSettings(std::nullopt);
        dirlist::forgetAll();
    }
    Using(const Using&) = delete;
    Using& operator=(const Using&) = delete;
};
struct Dark {
    Dark() { setTheme(Theme::dark); }
    ~Dark() { setTheme(Theme::light); }
    Dark(const Dark&) = delete;
    Dark& operator=(const Dark&) = delete;
};

// ---- the listing ----------------------------------------------------------------------------------------------
EVE_TEST(folder_orders_folders_first_in_natural_order) {
    const auto dir = scratch().folder(L"order");
    for (const auto* name : {L"b", L"10 dir", L"Zeta", L"2 dir", L"a"}) fs::create_directories(dir / name);
    for (const auto* name : {L"file10.txt", L"file2.txt", L"File1.txt", L"zebra.txt", L"\u00c9clair.txt", L"with space.txt"})
        makeFile(dir / name);
    const auto listing = listed(dir);
    CHECK(listing.folders == 5 && listing.files == 6 && listing.entries.size() == 11);
    const auto order = names(listing);
    CHECK((Names(order.begin(), order.begin() + 5) == Names{L"2 dir", L"10 dir", L"a", L"b", L"Zeta"}));
    const auto at = [&](std::wstring_view name) { return std::ranges::find(order, name) - order.begin(); };
    CHECK(at(L"File1.txt") < at(L"file2.txt") && at(L"file2.txt") < at(L"file10.txt"));   // numbers, not digits
    CHECK(at(L"file10.txt") < at(L"with space.txt") && at(L"with space.txt") < at(L"zebra.txt"));
    CHECK(listing.entries[5].size == 0 && listing.entries[0].folder() && !listing.entries[5].folder());
}
EVE_TEST(folder_counts_sizes_and_summary) {
    const auto dir = scratch().folder(L"counts");
    fs::create_directories(dir / L"one");
    fs::create_directories(dir / L"two");
    makeFile(dir / L"a.bin", 1000);
    makeFile(dir / L"b.bin", 548);
    makeFile(dir / L"empty.txt");
    makeFile(dir / L"read-only.txt", 0, FILE_ATTRIBUTE_READONLY);
    const auto listing = listed(dir);
    CHECK(listing.folders == 2 && listing.files == 4 && listing.bytes == 1548);
    CHECK(!listing.omitted && !listing.incomplete);
    const auto a = std::ranges::find(listing.entries, L"a.bin", &dirlist::Entry::name);
    CHECK(a != listing.entries.end() && a->size == 1000 && a->modified != 0);   // the directory entry carries both
    const auto locked = std::ranges::find(listing.entries, L"read-only.txt", &dirlist::Entry::name);
    CHECK(locked != listing.entries.end() && (locked->attributes & FILE_ATTRIBUTE_READONLY) && !locked->hidden());
    CHECK(dirlist::summaryText(listing, english()) == L"2 folders | 4 files | 1.5 KiB");
    CHECK(dirlist::summaryText(listing, french()) == L"2 dossiers | 4 fichiers | 1,5 Kio");
}
EVE_TEST(folder_hidden_entries_follow_explorers_settings) {
    const auto dir = scratch().folder(L"hidden");
    makeFile(dir / L"shown.txt");
    makeFile(dir / L"hidden.txt", 0, FILE_ATTRIBUTE_HIDDEN);
    makeFile(dir / L"protected.sys", 0, FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);
    makeFile(dir / L"system-only.dat", 0, FILE_ATTRIBUTE_SYSTEM);
    fs::create_directories(dir / L"hidden folder");
    CHECK(SetFileAttributesW((dir / L"hidden folder").c_str(), FILE_ATTRIBUTE_HIDDEN));
    const auto hiding = listed(dir, {{false, false}, {}});
    CHECK((names(hiding) == Names{L"shown.txt", L"system-only.dat"}));   // a SYSTEM file that is not hidden stays
    CHECK(hiding.files == 2 && hiding.folders == 0);
    const auto showing = listed(dir, {{true, false}, {}});
    CHECK((names(showing) == Names{L"hidden folder", L"hidden.txt", L"shown.txt", L"system-only.dat"}));
    CHECK(showing.entries[0].hidden() && showing.entries[0].folder() && !showing.entries[2].hidden());
    const auto everything = listed(dir, {{true, true}, {}});
    CHECK((names(everything) ==
           Names{L"hidden folder", L"hidden.txt", L"protected.sys", L"shown.txt", L"system-only.dat"}));
    CHECK((names(listed(dir, {{false, true}, {}})) == Names{L"shown.txt", L"system-only.dat"}));   // needs Hidden too
}
EVE_TEST(folder_cap_keeps_folders_and_counts_the_rest) {
    const auto dir = scratch().folder(L"cap");
    makeFiles(dir, 5, L"a");
    fs::create_directories(dir / L"z1");
    fs::create_directories(dir / L"z2");
    const auto listing = listed(dir, {{}, {3, std::chrono::seconds(3)}});
    CHECK(listing.entries.size() == 3 && listing.omitted == 4);
    CHECK(listing.folders == 2 && listing.files == 5 && !listing.incomplete);
    CHECK(listing.entries[0].folder() && listing.entries[1].folder() && !listing.entries[2].folder());   // folders win
    CHECK(dirlist::moreText(listing, english()) == L"\u2026 4 more items");
    const auto all = listed(dir, {{}, {100, std::chrono::seconds(3)}});
    CHECK(all.entries.size() == 7 && all.omitted == 0 && dirlist::moreText(all, english()).empty());
}
EVE_TEST(folder_stops_listing_when_the_time_budget_is_spent) {
    const auto dir = scratch().folder(L"budget");
    makeFiles(dir, 300);
    const auto listing = listed(dir, {{}, {20000, std::chrono::milliseconds(0)}});
    CHECK(listing.incomplete && !listing.entries.empty() && listing.entries.size() < 300);
    CHECK(listing.files == listing.entries.size());   // what was seen is consistent with what is counted
    CHECK(dirlist::summaryText(listing, english()).contains(L"+ files"));
    CHECK(dirlist::moreText(listing, english()) == L"\u2026 more items");
    CHECK(listed(dir).entries.size() == 300 && !listed(dir).incomplete);
}
EVE_TEST(folder_lists_reparse_points_without_following_them) {
    const auto target = scratch().folder(L"link-target");
    makeFile(target / L"inside-1.txt", 100);
    makeFile(target / L"inside-2.txt", 100);
    const auto dir = scratch().folder(L"links");
    const auto junction = dir / L"junction";
    const auto command = std::format(L"cmd /c mklink /J \"{}\" \"{}\" >nul 2>&1", junction.wstring(), target.wstring());
    if (_wsystem(command.c_str()) != 0) {
        std::cout << "skipped: cannot create a junction here" << std::endl;
        return;
    }
    auto cleanup = wil::scope_exit([&] { RemoveDirectoryW(junction.c_str()); });
    auto listing = listed(dir);
    CHECK(listing.entries.size() == 1 && listing.folders == 1 && listing.files == 0 && listing.bytes == 0);
    CHECK(listing.entries[0].folder() && listing.entries[0].reparseTag == IO_REPARSE_TAG_MOUNT_POINT);
    CHECK(dirlist::typeText(listing.entries[0], english()) == L"Junction");
    CHECK(dirlist::typeText(listing.entries[0], french()) == L"Jonction");
    CHECK(pageOf(dir).visible == 1);
    const auto symlink = dir / L"symlink";
    if (CreateSymbolicLinkW(symlink.c_str(), target.c_str(),
                            SYMBOLIC_LINK_FLAG_DIRECTORY | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        auto removeLink = wil::scope_exit([&] { RemoveDirectoryW(symlink.c_str()); });
        listing = listed(dir);
        CHECK(listing.folders == 2 && listing.files == 0 && listing.bytes == 0);
        const auto found = std::ranges::find(listing.entries, L"symlink", &dirlist::Entry::name);
        CHECK(found != listing.entries.end() && found->reparseTag == IO_REPARSE_TAG_SYMLINK);
        CHECK(dirlist::typeText(*found, english()) == L"Symbolic link");
    }
}
EVE_TEST(folder_lists_locked_files_without_opening_them) {
    const auto dir = scratch().folder(L"locked");
    wil::unique_hfile busy(CreateFileW(extended(dir / L"busy.db").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                       CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    CHECK(busy);   // no sharing at all: nothing else can open it
    CHECK((names(listed(dir)) == Names{L"busy.db"}));
    CHECK(pageOf(dir, 500, 300).visible == 1);
}
EVE_TEST(folder_survives_hostile_and_long_names) {
    const auto dir = scratch().folder(L"names");
    const std::wstring longName(250, L'n');
    const Names hostile{longName + L".txt", L"evil\u202egpj.exe", std::wstring(L"lone\xd800.txt"),
                        L"\u05e9\u05dc\u05d5\u05dd.txt", L"\u0645\u0631\u062d\u0628\u0627.txt", L"\u65e5\u672c\u8a9e.txt",
                        L"\U0001F600 smile.txt", L"with  two  spaces.txt", L"trailing-dot-inside.a.b.c"};
    for (const auto& name : hostile) makeFile(dir / name);
    const auto listing = listed(dir);
    CHECK(listing.files == hostile.size() && listing.entries.size() == hostile.size());
    const auto result = pageOf(dir, 400, 400);
    CHECK(result.visible == hostile.size() && result.total == 0);
    CHECK(dirlist::shownName(L"evil\u202egpj.exe") == L"evil?gpj.exe");
    CHECK(inked(result.bitmap, 0, 86, 400, 400, solid(kWhite)));
}

// ---- failures -------------------------------------------------------------------------------------------------
EVE_TEST(folder_reports_unusable_paths) {
    const auto dir = scratch().folder(L"failures");
    const auto failure = [&](std::wstring_view path, UINT side = 256, Viewport view = {}) {
        const auto result = folderPage(path, english(), side, view, 0);
        CHECK(!result);
        return result.error().hr;
    };
    CHECK(failure((dir / L"missing").wstring()) == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND));
    CHECK(failure((dir / L"missing" / L"deeper").wstring()) == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND));
    makeFile(dir / L"plain.txt", 10);
    CHECK(failure((dir / L"plain.txt").wstring()) == HRESULT_FROM_WIN32(ERROR_DIRECTORY));
    CHECK(failure(L"") == E_INVALIDARG);
    CHECK(failure(std::wstring_view(L"a\0b", 3)) == E_INVALIDARG);
    CHECK(failure(dir.wstring(), 0) == E_INVALIDARG);      // no pane and no side: nothing to draw
    CHECK(failure(dir.wstring(), 4096) == E_INVALIDARG);   // bigger than any page
}
EVE_TEST(folder_reports_access_denied) {
    const auto dir = scratch().folder(L"denied");
    const auto command = std::format(L"cmd /c icacls \"{}\" /deny *S-1-1-0:(RD) >nul 2>&1", dir.wstring());
    if (_wsystem(command.c_str()) != 0) {
        std::cout << "skipped: cannot change the permissions here" << std::endl;
        return;
    }
    auto restore = wil::scope_exit([&] {
        const auto undo = std::format(L"cmd /c icacls \"{}\" /remove:d *S-1-1-0 >nul 2>&1", dir.wstring());
        _wsystem(undo.c_str());
    });
    const auto result = folderPage(dir.wstring(), english(), 256, {}, 0);
    CHECK(!result && result.error().hr == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED));
}
EVE_TEST(folder_handles_long_paths_and_separators) {
    auto deep = scratch().folder(L"deep");
    for (int i = 0; i < 3; ++i) deep /= std::wstring(90, L'd');
    fs::create_directories(extended(deep));
    makeFile(deep / L"inside.txt", 7);
    makeFile(deep / (std::wstring(250, L'x') + L".md"));
    CHECK(deep.wstring().size() > MAX_PATH);
    const auto plain = pageOf(deep, 500, 300);
    CHECK(plain.visible == 2 && plain.total == 0);
    CHECK(same(plain.bitmap, pageOf(deep.wstring() + L"\\", 500, 300).bitmap));
    CHECK(same(plain.bitmap, take(folderPage(extended(deep), english(), 0, {500, 300, 96}, 0)).bitmap));

    const auto dir = scratch().folder(L"separators");
    makeFiles(dir, 4);
    const auto base = pageOf(dir, 500, 300);
    auto forward = dir.generic_wstring();
    CHECK(same(base.bitmap, pageOf(forward, 500, 300).bitmap));
    CHECK(same(base.bitmap, pageOf(dir.wstring() + L"\\\\", 500, 300).bitmap));   // any number of trailing separators
}
EVE_TEST(folder_lists_the_root_of_a_drive) {
    wchar_t windows[MAX_PATH]{};
    CHECK(GetWindowsDirectoryW(windows, MAX_PATH) >= 3);
    const std::wstring root(windows, 3);   // "C:\"
    for (const auto& path : {root, root.substr(0, 2)}) {
        const auto result = take(folderPage(path, english(), 0, {600, 400, 96}, 0));
        CHECK(result.bitmap.width == 600 && result.bitmap.height == 400);
    }
}

// ---- the page -------------------------------------------------------------------------------------------------
EVE_TEST(folder_empty_folder_is_a_page_not_an_error) {
    const auto dir = scratch().folder(L"empty");
    const auto result = pageOf(dir, 500, 400);
    CHECK(result.total == 0 && result.visible == 0 && result.first == 0);
    CHECK(result.bitmap.width == 500 && result.bitmap.height == 400);
    const auto layout = dirlist::layoutOf(500, 400, 96, false);
    CHECK(pixel(result.bitmap, 1, 1) == solid(kPanel));                                            // the header panel
    CHECK(pixel(result.bitmap, 1, static_cast<UINT>(layout.listTop) - 1) == solid(kWhite));   // no column headings
    CHECK(inked(result.bitmap, 0, layout.headerHeight, 500, 400, solid(kWhite)));             // the message
    CHECK(dirlist::summaryText(listed(dir), english()) == L"0 folders | 0 files | 0 B");
}
EVE_TEST(folder_page_reports_rows_for_scrolling) {
    const auto dir = scratch().folder(L"scroll");
    makeFiles(dir, 100);
    const auto capacity = dirlist::layoutOf(760, 400, 96, false).capacity;
    CHECK(capacity > 5 && capacity < 100);
    const auto top = pageOf(dir, 760, 400);
    CHECK(top.total == 100 && top.first == 0 && top.visible == capacity);
    const auto middle = pageOf(dir, 760, 400, 40);
    CHECK(middle.total == 100 && middle.first == 40 && middle.visible == capacity);
    CHECK(!same(top.bitmap, middle.bitmap));
    const auto end = pageOf(dir, 760, 400, 100 - capacity);
    CHECK(end.first == 100 - capacity && end.visible == capacity);
    const auto beyond = pageOf(dir, 760, 400, 1'000'000);   // far past the end: the last full page
    CHECK(beyond.first == 100 - capacity && beyond.visible == capacity && beyond.total == 100);
    CHECK(same(beyond.bitmap, end.bitmap));
    const auto huge = take(folderPage(dir.wstring(), english(), 0, {760, 400, 96}, SIZE_MAX));
    CHECK(huge.first == 100 - capacity);

    const auto few = scratch().folder(L"scroll-few");
    makeFiles(few, 5);
    const auto fits = pageOf(few, 760, 400, 3);   // everything fits: nothing to scroll, the start is clamped
    CHECK(fits.total == 0 && fits.visible == 5 && fits.first == 0);
}
EVE_TEST(folder_scrolling_reuses_the_listing_until_the_folder_changes) {
    const auto dir = scratch().folder(L"cache");
    makeFiles(dir, 40);
    dirlist::forgetAll();
    const auto before = dirlist::scans();
    for (const size_t first : std::array<size_t, 4>{0, 10, 25, 3}) CHECK(pageOf(dir, 760, 300, first).total == 40);
    CHECK(dirlist::scans() == before + 1);
    Sleep(60);   // the folder's write time has to leave the tick of the files created above
    makeFile(dir / L"new-file.txt");
    const auto grown = pageOf(dir, 760, 300);
    CHECK(dirlist::scans() == before + 2 && grown.total == 41);
    CHECK(take(dirlist::cached(dir.wstring(), {}, std::chrono::milliseconds(0)))->entries.size() == 41);   // expired
    CHECK(dirlist::scans() == before + 3);
}
EVE_TEST(folder_cache_is_bounded_and_keyed_by_visibility) {
    dirlist::forgetAll();
    const auto before = dirlist::scans();
    std::vector<fs::path> dirs;
    for (int i = 0; i < 6; ++i) {
        dirs.push_back(scratch().folder(std::format(L"slot{}", i)));
        makeFiles(dirs.back(), 2);
        (void)take(dirlist::cached(dirs.back().wstring(), {}));
    }
    CHECK(dirlist::scans() == before + 6);
    (void)take(dirlist::cached(dirs.back().wstring(), {}));   // the newest is still cached
    CHECK(dirlist::scans() == before + 6);
    (void)take(dirlist::cached(dirs.front().wstring(), {}));  // the oldest was evicted (four slots)
    CHECK(dirlist::scans() == before + 7);
    (void)take(dirlist::cached(dirs.front().wstring(), {{true, false}, {}}));   // other visibility, other listing
    CHECK(dirlist::scans() == before + 8);
    (void)take(dirlist::cached(dirs.front().wstring(), {{true, false}, {}}));
    CHECK(dirlist::scans() == before + 8);
}
EVE_TEST(folder_page_shapes_and_scales) {
    const auto dir = scratch().folder(L"shapes");
    fs::create_directories(dir / L"sub");
    makeFiles(dir, 5);
    const auto square = take(folderPage(dir.wstring(), english(), 256, {}, 0));
    CHECK(square.bitmap.width == 256 && square.bitmap.height == 256 && square.visible == 6);
    const auto wide = pageOf(dir, 900, 300);
    CHECK(wide.bitmap.width == 900 && wide.bitmap.height == 300);
    const auto clamped = pageOf(dir, 10, 10);   // panes are never smaller than 240 x 160
    CHECK(clamped.bitmap.width == 240 && clamped.bitmap.height == 160);
    const auto huge = pageOf(dir, 5000, 5000);   // nor bigger than the largest page
    CHECK(huge.bitmap.width == maxSide && huge.bitmap.height == maxSide);

    const auto scaled = pageOf(dir, 760, 500, 0, 144);
    const auto layout = dirlist::layoutOf(760, 500, 144, false);
    CHECK(scaled.bitmap.width == 760 && layout.rowHeight == 36 && layout.listTop == 129);
    CHECK(scaled.visible == 6);
    const auto stripe = static_cast<UINT>(layout.listTop + layout.rowHeight) + 3;   // row 1 is striped
    CHECK(pixel(scaled.bitmap, 1, stripe) == solid(kPanel) && pixel(scaled.bitmap, 1, stripe + 36) == solid(kWhite));
    CHECK(dirlist::layoutOf(760, 500, 384, false).rowHeight == 96);
    CHECK(pageOf(dir, 760, 500, 0, 0).bitmap.height == 500);   // an unknown DPI is 96
    CHECK(same(pageOf(dir, 760, 500, 0, 0).bitmap, pageOf(dir, 760, 500, 0, 96).bitmap));
}
EVE_TEST(folder_columns_follow_the_pane_width) {
    const auto wide = dirlist::layoutOf(760, 600, 96, false);
    CHECK(wide.showType && wide.showSize && wide.showModified);
    CHECK(wide.nameLeft < wide.nameRight && wide.nameRight < wide.typeLeft && wide.typeRight < wide.sizeLeft);
    CHECK(wide.sizeRight < wide.modifiedLeft && wide.modifiedRight == 760 - wide.margin);
    bool lostModified = false, lostType = false, lostSize = false;
    for (UINT width = 760; width >= 120; --width) {
        const auto layout = dirlist::layoutOf(width, 600, 96, false);
        CHECK(!layout.showModified || layout.showType);   // Modified goes first, then Type, then Size
        CHECK(!layout.showType || layout.showSize);
        CHECK(layout.nameRight - layout.margin >= 128 || !layout.showSize);   // the name keeps a readable width
        lostModified |= !layout.showModified;
        lostType |= !layout.showType;
        lostSize |= !layout.showSize;
        if (layout.showSize) CHECK(layout.sizeLeft >= layout.nameRight);
    }
    CHECK(lostModified && lostType && lostSize);
    const auto narrow = dirlist::layoutOf(240, 400, 96, false);   // the smallest pane keeps the size
    CHECK(narrow.showSize && !narrow.showType && !narrow.showModified);
    const auto tall = dirlist::layoutOf(760, 1000, 96, true);
    CHECK(tall.footerHeight == 24 && tall.listBottom == 976 && tall.capacity == (976 - 86) / 24);
    CHECK(dirlist::layoutOf(300, 30, 96, true).capacity == 0);   // degenerate sizes never underflow
    const auto scaled = dirlist::layoutOf(1200, 600, 144, false);
    CHECK(scaled.margin == 21 && scaled.glyph == 24 && scaled.headerHeight == 90 && scaled.columnHeight == 39);
}
EVE_TEST(folder_page_draws_the_columns_the_pane_can_hold) {
    const auto dir = scratch().folder(L"columns");
    fs::create_directories(dir / L"folder-row");
    const FILETIME stamp{0xd53e8000, 0x01dab6a9};
    makeFile(dir / L"file-row.bin", 2048, FILE_ATTRIBUTE_NORMAL, &stamp);
    const auto wide = pageOf(dir, 900, 300);
    const auto layout = dirlist::layoutOf(900, 300, 96, false);
    const float row0 = layout.listTop, row1 = row0 + layout.rowHeight, end = row1 + layout.rowHeight;
    const auto white = solid(kWhite), striped = solid(kPanel);
    CHECK(inked(wide.bitmap, layout.nameLeft, row0, layout.nameRight, row1, white));
    CHECK(inked(wide.bitmap, layout.typeLeft, row0, layout.typeRight, row1, white));
    CHECK(inked(wide.bitmap, layout.modifiedLeft, row0, layout.modifiedRight, row1, white));
    CHECK(!inked(wide.bitmap, layout.sizeLeft, row0, layout.sizeRight, row1, white));   // a folder has no size
    CHECK(inked(wide.bitmap, layout.sizeLeft, row1, layout.sizeRight, end, striped));
    CHECK(inked(wide.bitmap, layout.margin, row0, layout.margin + layout.glyph, row1, white));   // the glyphs
    CHECK(inked(wide.bitmap, layout.margin, row1, layout.margin + layout.glyph, end, striped));
    CHECK(!inked(wide.bitmap, 0, end, 900, 300, white));   // nothing below the last row

    const auto narrow = pageOf(dir, 240, 300);
    const auto slim = dirlist::layoutOf(240, 300, 96, false);
    CHECK(inked(narrow.bitmap, slim.sizeLeft, slim.listTop + slim.rowHeight, slim.sizeRight,
                slim.listTop + 2 * slim.rowHeight, striped));   // the size survives on a narrow pane
    CHECK(slim.nameRight < slim.sizeLeft && slim.sizeRight == 240 - slim.margin);
}
EVE_TEST(folder_dark_theme_uses_the_dark_palette) {
    const auto dir = scratch().folder(L"dark");
    makeFiles(dir, 3);
    const auto layout = dirlist::layoutOf(500, 400, 96, false);
    const auto row0 = static_cast<UINT>(layout.listTop) + 3, row1 = row0 + static_cast<UINT>(layout.rowHeight);
    const auto light = pageOf(dir, 500, 400);
    CHECK(pixel(light.bitmap, 1, 1) == solid(kPanel) && pixel(light.bitmap, 1, row0) == solid(kWhite));
    CHECK(pixel(light.bitmap, 1, row1) == solid(kPanel));
    {
        Dark dark;
        const auto page = pageOf(dir, 500, 400);
        CHECK(pixel(page.bitmap, 1, 1) == solid(kDarkPanel) && pixel(page.bitmap, 1, row0) == solid(kDarkPage));
        CHECK(pixel(page.bitmap, 1, row1) == solid(kDarkPanel));
        CHECK(!same(light.bitmap, page.bitmap));
    }
    CHECK(same(light.bitmap, pageOf(dir, 500, 400).bitmap));   // the light theme is back
}
EVE_TEST(folder_dims_hidden_entries) {
    const auto dir = scratch().folder(L"dim");
    for (const auto* name : {L"a", L"b", L"c"}) fs::create_directories(dir / name);
    CHECK(SetFileAttributesW((dir / L"c").c_str(), FILE_ATTRIBUTE_HIDDEN));
    const Using showing({{true, false}, {}});
    const auto result = pageOf(dir, 500, 400);
    CHECK(result.visible == 3);
    const auto layout = dirlist::layoutOf(500, 400, 96, false);
    // The front flap of the folder glyph covers units 6..14 of its 16-unit cell: sample its middle in rows 0 and 2.
    const auto x = static_cast<UINT>(layout.margin) + 8;
    const auto y = [&](int row) { return static_cast<UINT>(layout.listTop + float(row) * layout.rowHeight) + 4 + 10; };
    const auto normal = pixel(result.bitmap, x, y(0)), dimmed = pixel(result.bitmap, x, y(2));
    CHECK(normal == solid(0x54aeff));
    CHECK(dimmed[0] > 240 && dimmed[1] > 200 && dimmed[2] > 150 && dimmed[3] == 255);   // paler, not gone
    CHECK(dimmed[2] > normal[2] + 40 && dimmed == pixel(result.bitmap, x + 3, y(2) - 2));   // one even wash, no overlaps
}

// ---- texts ----------------------------------------------------------------------------------------------------
EVE_TEST(folder_text_groups_digits_and_counts_nouns) {
    CHECK(dirlist::countText(0, english()) == L"0" && dirlist::countText(999, english()) == L"999");
    CHECK(dirlist::countText(1234567, english()) == L"1,234,567" && dirlist::countText(1000, english()) == L"1,000");
    CHECK(dirlist::countText(1234567, french()) == L"1\u00a0234\u00a0567");
    dirlist::Listing listing;
    CHECK(dirlist::summaryText(listing, english()) == L"0 folders | 0 files | 0 B");
    CHECK(dirlist::summaryText(listing, french()) == L"0 dossier | 0 fichier | 0 o");   // French: 0 and 1 are singular
    listing.folders = 1;
    listing.files = 1;
    listing.bytes = 1536;
    CHECK(dirlist::summaryText(listing, english()) == L"1 folder | 1 file | 1.5 KiB");
    listing.folders = 12345;
    listing.files = 2;
    listing.bytes = 3ull << 30;
    CHECK(dirlist::summaryText(listing, english()) == L"12,345 folders | 2 files | 3.0 GiB");
    CHECK(dirlist::summaryText(listing, french()) == L"12\u00a0345 dossiers | 2 fichiers | 3,0 Gio");
    listing.incomplete = true;
    listing.folders = 1;
    CHECK(dirlist::summaryText(listing, english()) == L"1+ folders | 2+ files | 3.0 GiB+");
    CHECK(dirlist::moreText(listing, english()) == L"\u2026 more items");
    listing.omitted = 4321;
    CHECK(dirlist::moreText(listing, english()) == L"\u2026 4,321+ more items");
    listing.incomplete = false;
    CHECK(dirlist::moreText(listing, english()) == L"\u2026 4,321 more items");
    CHECK(dirlist::moreText(listing, french()) == L"\u2026 4\u00a0321 \u00e9l\u00e9ments de plus");
    listing.omitted = 0;
    CHECK(dirlist::moreText(listing, english()).empty());
}
EVE_TEST(folder_text_names_and_titles) {
    CHECK(dirlist::shownName(L"plain.txt") == L"plain.txt" && dirlist::shownName(L"").empty());
    CHECK(dirlist::shownName(L"a\u202egpj.exe") == L"a?gpj.exe");   // right-to-left override
    CHECK(dirlist::shownName(L"a\u200fb\u2066c\u061cd") == L"a?b?c?d");
    CHECK(dirlist::shownName(L"tab\there\x7f\x85") == L"tab?here??");
    CHECK(dirlist::shownName(std::wstring(L"x\xd800y")) == L"x?y");   // a lone surrogate
    CHECK(dirlist::shownName(L"\U0001F600 ok") == L"\U0001F600 ok");   // a surrogate pair stays
    CHECK(dirlist::shownName(std::wstring(400, L'n')).size() == 260);
    CHECK(dirlist::shownName(std::wstring(259, L'n') + L"\U0001F600") == std::wstring(259, L'n') + L"?");

    CHECK(dirlist::folderTitle(L"C:\\Users\\me\\Pictures") == L"Pictures");
    CHECK(dirlist::folderTitle(L"C:\\Users\\me\\Pictures\\\\") == L"Pictures");
    CHECK(dirlist::folderTitle(L"C:/forward/slashes/") == L"slashes");
    CHECK(dirlist::folderTitle(L"C:\\") == L"C:\\" && dirlist::folderTitle(L"C:") == L"C:\\");
    CHECK(dirlist::folderTitle(L"\\\\server\\share") == L"\\\\server\\share");
    CHECK(dirlist::folderTitle(L"\\\\server\\share\\dir\\sub") == L"sub");
    CHECK(dirlist::folderTitle(LR"(\\?\C:\long\dir)") == L"dir");
    CHECK(dirlist::folderTitle(LR"(\\?\UNC\server\share\x)") == L"x");
    CHECK(dirlist::folderTitle(LR"(\\?\UNC\server\share)") == L"\\\\server\\share");
    CHECK(dirlist::folderTitle(L"relative") == L"relative");

    CHECK(dirlist::dotExtension(L"a.tar.gz") == L".gz" && dirlist::dotExtension(L".gitignore") == L".gitignore");
    CHECK(dirlist::dotExtension(L"Makefile").empty() && dirlist::dotExtension(L"trailing.").empty());
    CHECK(dirlist::dotExtension(L"x." + std::wstring(70, L'e')).empty());   // not an extension any more
}
EVE_TEST(folder_text_types_and_dates) {
    dirlist::Entry folder{L"dir", 0, 0, FILE_ATTRIBUTE_DIRECTORY};
    CHECK(dirlist::typeText(folder, english()) == L"File folder");
    CHECK(dirlist::typeText(folder, french()) == L"Dossier de fichiers");
    folder.attributes |= FILE_ATTRIBUTE_REPARSE_POINT;
    folder.reparseTag = IO_REPARSE_TAG_SYMLINK;
    CHECK(dirlist::typeText(folder, english()) == L"Symbolic link" && dirlist::typeText(folder, french()) == L"Lien symbolique");
    folder.reparseTag = 0x9000001a;   // a cloud folder is still just a folder
    CHECK(dirlist::typeText(folder, english()) == L"File folder");

    const dirlist::Entry unknown{L"notes.eve-unregistered", 10, 0, FILE_ATTRIBUTE_NORMAL};
    CHECK(dirlist::typeText(unknown, english()) == L"EVE-UNREGISTERED File");
    CHECK(dirlist::typeText(unknown, french()) == L"Fichier EVE-UNREGISTERED");
    const dirlist::Entry bare{L"Makefile", 10, 0, FILE_ATTRIBUTE_NORMAL};
    CHECK(dirlist::typeText(bare, english()) == L"File" && dirlist::typeText(bare, french()) == L"Fichier");
    const dirlist::Entry text{L"read me.TXT", 10, 0, FILE_ATTRIBUTE_NORMAL};
    const auto registered = dirlist::typeText(text, english());   // Windows' own wording, whatever the language
    CHECK(!registered.empty() && registered != L"TXT File" && registered == dirlist::typeText(text, english()));

    const SYSTEMTIME noon{2024, 6, 6, 15, 12, 0, 0, 0};   // 2024-06-15 12:00 UTC: June 15 or 16 anywhere
    FILETIME utc{};
    CHECK(SystemTimeToFileTime(&noon, &utc));
    const auto ticks = (uint64_t(utc.dwHighDateTime) << 32) | utc.dwLowDateTime;
    const auto american = dirlist::dateText(ticks, L"en-US");
    CHECK(american.contains(L"2024") && american.contains(L":") && american.contains(L"6/1"));
    const auto european = dirlist::dateText(ticks, L"fr-FR");
    CHECK(european.contains(L"2024") && european.contains(L":") && european != american);
    CHECK(dirlist::dateText(0, L"en-US").empty());   // the file system gave no time
    (void)dirlist::dateText(ticks, L"not-a-locale-name");   // an unusable locale yields a text or nothing, never a throw
}
EVE_TEST(folder_settings_follow_explorer_unless_overridden) {
    const auto explorer = dirlist::explorerVisibility();
    dirlist::forgetAll();
    CHECK(dirlist::settings().visibility == explorer && dirlist::settings().limits.entries == 20000);
    CHECK(dirlist::settings().limits.budget == std::chrono::milliseconds(3000));
    {
        const Using replaced({{!explorer.hidden, !explorer.system}, {7, std::chrono::milliseconds(1)}});
        CHECK(dirlist::settings().limits.entries == 7 && dirlist::settings().visibility.hidden == !explorer.hidden);
    }
    CHECK(dirlist::settings().visibility == explorer && dirlist::settings().limits.entries == 20000);
}

// ---- robustness -----------------------------------------------------------------------------------------------
EVE_TEST(folder_serves_concurrent_requests) {
    const auto first = scratch().folder(L"threads-a"), second = scratch().folder(L"threads-b");
    makeFiles(first, 30);
    makeFiles(second, 45);
    dirlist::forgetAll();
    const auto expectFirst = checksum(pageOf(first, 500, 300, 0).bitmap);
    const auto expectSecond = checksum(pageOf(second, 500, 300, 0).bitmap);
    std::atomic<int> failures{0};
    std::mutex lock;
    std::string message;
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&, t] {
            try {
                auto com = wil::CoInitializeEx(COINIT_MULTITHREADED);
                for (int i = 0; i < 6; ++i) {
                    const bool odd = (i + t) % 2 != 0;
                    const auto result = pageOf(odd ? first : second, 500, 300, 0);
                    if (result.total != (odd ? 30u : 45u) || checksum(result.bitmap) != (odd ? expectFirst : expectSecond))
                        ++failures;
                    (void)pageOf(odd ? first : second, 500, 300, static_cast<size_t>(i) * 3);
                }
            } catch (const std::exception& e) {
                std::scoped_lock guard(lock);
                message = e.what();
                ++failures;
            }
        });
    for (auto& thread : threads) thread.join();
    if (failures) throw std::runtime_error("concurrent folder pages failed: " + message);
}
// Creating and removing 20,000 files takes about ten seconds, so this one only runs when EVE_TEST_LARGE is set.
EVE_TEST(folder_real_cap_lists_twenty_thousand_entries) {
    if (!GetEnvironmentVariableW(L"EVE_TEST_LARGE", nullptr, 0)) {
        std::cout << "skipped: set EVE_TEST_LARGE=1 to list 20,050 real files" << std::endl;
        return;
    }
    constexpr int files = 20'050;
    const auto dir = scratch().folder(L"cap-real");
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < files; ++i) makeFile(dir / std::format(L"n{:05}.dat", i));
    fs::create_directories(dir / L"zz-last-folder");   // NTFS lists it after the files; it still wins a slot
    const auto created = std::chrono::steady_clock::now();
    const auto listing = listed(dir);
    const auto listedAt = std::chrono::steady_clock::now();
    CHECK(listing.entries.size() == 20'000 && listing.omitted == 51 && listing.files == files && listing.folders == 1);
    CHECK(listing.entries[0].name == L"zz-last-folder" && listing.entries[1].name == L"n00000.dat");
    CHECK(!listing.incomplete);
    const auto result = pageOf(dir, 760, 700, 1'000'000);
    const auto capacity = dirlist::layoutOf(760, 700, 96, true).capacity;
    CHECK(result.total == 20'000 && result.first == 20'000 - capacity && result.visible == capacity);
    const auto footer = static_cast<UINT>(700 - dirlist::layoutOf(760, 700, 96, true).footerHeight);
    CHECK(pixel(result.bitmap, 1, footer) == solid(kRule) && pixel(result.bitmap, 1, footer + 3) == solid(kPanel));
    using Milliseconds = std::chrono::duration<double, std::milli>;
    std::cout << std::format("20,050 files: created in {:.0f} ms, listed in {:.0f} ms", Milliseconds(created - started).count(),
                             Milliseconds(listedAt - created).count())
              << std::endl;
}
EVE_TEST(folder_cap_and_incomplete_pages_show_a_footer) {
    const auto dir = scratch().folder(L"footer");
    makeFiles(dir, 200);
    const auto layout = dirlist::layoutOf(500, 400, 96, true);
    const auto footer = static_cast<UINT>(400 - layout.footerHeight);
    const auto inkedFooter = [&](const PreviewPage& page) {
        return inked(page.bitmap, layout.margin, static_cast<float>(footer) + 2, 490, 398, solid(kPanel));
    };
    {
        const Using capped({{}, {150, std::chrono::seconds(3)}});
        const auto page = pageOf(dir, 500, 400);
        CHECK(page.total == 150 && pixel(page.bitmap, 1, footer) == solid(kRule));
        CHECK(pixel(page.bitmap, 1, footer + 3) == solid(kPanel) && inkedFooter(page));   // "… 50 more items"
        CHECK(page.visible == layout.capacity);
    }
    {
        const Using hurried({{}, {20000, std::chrono::milliseconds(0)}});
        const auto page = pageOf(dir, 500, 400);
        CHECK(page.total > 0 && page.total < 200 && pixel(page.bitmap, 1, footer) == solid(kRule));
    }
    const auto complete = pageOf(dir, 500, 400);   // nothing is missing: no footer, the list uses the space
    CHECK(complete.total == 200 && pixel(complete.bitmap, 1, footer) != solid(kRule));
    CHECK(complete.visible == dirlist::layoutOf(500, 400, 96, false).capacity);
}

// ---- pictures to look at --------------------------------------------------------------------------------------
// A project folder of the kind the preview pane meets: a dozen folders and sixty files of every size and age.
fs::path makeProject(const fs::path& dir) {
    constexpr uint64_t KiB = 1024;
    struct Item {
        const wchar_t* name;
        uint64_t size;
        DWORD attributes = FILE_ATTRIBUTE_NORMAL;
    };
    const Item files[]{
        {L"README.md", 4 * KiB + 100}, {L"LICENSE", KiB}, {L"package.json", 1331}, {L"package-lock.json", 412 * KiB},
        {L"tsconfig.json", 612}, {L".gitignore", 184}, {L".env.example", 96}, {L".editorconfig", 203},
        {L"Dockerfile", 1126}, {L"Makefile", 2458}, {L"docker-compose.yml", 1843}, {L"index.html", 12 * KiB + 600},
        {L"styles.css", 38 * KiB}, {L"app.js", 64 * KiB}, {L"app.min.js", 182 * KiB}, {L"main.ts", 9 * KiB + 200},
        {L"vite.config.ts", 1229}, {L"logo.svg", 3 * KiB + 400}, {L"hero.png", 2 * MiB - 200 * KiB},
        {L"favicon.ico", 15 * KiB}, {L"photo-01.jpg", 3 * MiB + 100 * KiB}, {L"photo-02.jpg", 5 * MiB + 800 * KiB},
        {L"photo-03.jpg", MiB + 200 * KiB}, {L"photo-04.jpg", 4 * MiB}, {L"photo-05.jpg", 6 * MiB + 700 * KiB},
        {L"photo-06.jpg", 2 * MiB + 300 * KiB}, {L"notes.txt", 2 * KiB + 200}, {L"report-2024-Q3.pdf", 2 * MiB + 300 * KiB},
        {L"budget.xlsx", 48 * KiB}, {L"slides.pptx", 12 * MiB + 500 * KiB}, {L"backup.zip", 84 * MiB},
        {L"archive.7z", 19 * MiB}, {L"data.csv", 3 * MiB + 400 * KiB}, {L"dump.sql", 110 * MiB},
        {L"database.sqlite", 24 * MiB}, {L"song.mp3", 7 * MiB + 100 * KiB}, {L"demo.mp4", 230 * MiB},
        {L"font.woff2", 42 * KiB}, {L"changelog.md", 18 * KiB}, {L"CONTRIBUTING.md", 5 * KiB + 600},
        {L"CODEOWNERS", 240}, {L"yarn.lock", MiB + 400 * KiB}, {L"eslint.config.js", 2 * KiB + 100},
        {L"jest.config.ts", 900}, {L"schema.graphql", 24 * KiB}, {L"sitemap.xml", 7 * KiB + 700}, {L"robots.txt", 88},
        {L"service-worker.js", 11 * KiB}, {L"setup.ps1", 3 * KiB + 100}, {L"todo.txt", 512}, {L"one-byte.bin", 1},
        {L"empty.txt", 0}, {L".DS_Store", 6 * KiB, FILE_ATTRIBUTE_HIDDEN},
        {L"Thumbs.db", 24 * KiB, FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM},
        {L"a-really-long-file-name-that-keeps-going-and-going-until-it-has-to-be-trimmed-with-an-ellipsis.test.ts", 4 * KiB},
        {L"2024-annual-summary-final-v3-reviewed-by-legal-and-finance-departments.docx", 96 * KiB},
        {L"screenshot 2025-01-14 at 09.41.22.png", 812 * KiB}, {L"Caf\u00e9 menu \u2013 \u00e9t\u00e9.txt", KiB},
        {L"yarn-error.log", 3 * KiB}, {L"coverage-summary.json", 6 * KiB}, {L"webpack.config.js", 2 * KiB + 300}};
    const wchar_t* folders[]{L".git", L".github", L"assets", L"build", L"config", L"docs",
                             L"node_modules", L"packages", L"public", L"scripts", L"src", L"tests"};
    const auto when = [](size_t i) {
        return timeOf(2019 + static_cast<int>(i * 5 % 7), 1 + static_cast<int>(i * 7 % 12), 1 + static_cast<int>(i * 11 % 28),
                      static_cast<int>(i * 3 % 24), static_cast<int>(i * 13 % 60));
    };
    for (size_t i = 0; i < std::size(folders); ++i) {
        fs::create_directories(dir / folders[i]);
        touch(dir / folders[i], when(i + 3));
    }
    CHECK(SetFileAttributesW((dir / L".git").c_str(), FILE_ATTRIBUTE_HIDDEN));
    for (size_t i = 0; i < std::size(files); ++i) {
        const auto modified = when(i);
        makeFile(dir / files[i].name, files[i].size, files[i].attributes, &modified);
    }
    return dir;
}

// With EVE_LOOK_DIR set, renders the fixtures below as PNG files there, to be judged by eye.
EVE_TEST(folder_renders_fixtures_to_look_at) {
    wchar_t target[MAX_PATH]{};
    const auto length = GetEnvironmentVariableW(L"EVE_LOOK_DIR", target, MAX_PATH);
    if (!length || length >= MAX_PATH) {
        std::cout << "skipped: set EVE_LOOK_DIR to a folder to get PNG files of the page" << std::endl;
        return;
    }
    const fs::path out(target);
    fs::create_directories(out);
    const auto save = [&](std::wstring_view name, const PreviewPage& page) {
        writePng(page.bitmap, (out / std::format(L"{}.png", name)).c_str());
    };
    const dirlist::Settings explorer{{true, false}, {}};   // hidden files shown, system files not: Explorer's default
    const auto project = makeProject(scratch().folder(L"project"));
    const auto few = scratch().folder(L"few");
    fs::create_directories(few / L"images");
    makeFile(few / L"notes.txt", 1234);
    makeFile(few / L"Budget 2025.xlsx", 48 * 1024);
    const auto odd = scratch().folder(L"odd-names");
    for (const auto* name : {L"\u05e9\u05dc\u05d5\u05dd \u05e2\u05d5\u05dc\u05dd.txt",
                             L"\u0645\u0631\u062d\u0628\u0627 \u0628\u0627\u0644\u0639\u0627\u0644\u0645.md",
                             L"\u65e5\u672c\u8a9e\u306e\u30d5\u30a1\u30a4\u30eb\u540d.docx", L"\U0001F600 smile \U0001F680.txt",
                             L"evil\u202egpj.exe", L"no-extension", L".hidden-style-name", L"many.dots.in.this.name.tar.gz"})
        makeFile(odd / name, 2048);
    makeFile(odd / (std::wstring(250, L'w') + L".ext"), 10);
    const auto none = scratch().folder(L"empty-project");
    {
        const Using visible(explorer);
        CHECK(listed(project, explorer).folders == 12 && listed(project, explorer).files == 60);
        save(L"project-760x900", pageOf(project, 760, 900));
        save(L"project-760x900-end", pageOf(project, 760, 900, 1'000'000));
        save(L"project-760x500-middle", pageOf(project, 760, 500, 30));
        save(L"project-320x600", pageOf(project, 320, 600));
        save(L"project-240x480", pageOf(project, 240, 480));
        save(L"project-dpi144", pageOf(project, 1100, 1000, 0, 144));
        save(L"project-fr", take(folderPage(project.wstring(), french(), 0, {760, 700, 96}, 0)));
        save(L"project-square-256", take(folderPage(project.wstring(), english(), 256, {}, 0)));
        save(L"few-500x300", pageOf(few, 500, 300));
        save(L"odd-names-760x500", pageOf(odd, 760, 500));
        save(L"odd-names-240x400", pageOf(odd, 240, 400));
        save(L"empty-500x300", pageOf(none, 500, 300));
        save(L"drive-root-760x500", take(folderPage(L"C:\\", english(), 0, {760, 500, 96}, 0)));
        Dark dark;
        save(L"project-dark", pageOf(project, 760, 700));
        save(L"project-dark-narrow", pageOf(project, 320, 500));
        save(L"empty-dark", pageOf(none, 500, 300));
    }
    {
        const Using everything({{true, true}, {}});
        save(L"project-hidden-and-system-760x500", pageOf(project, 760, 500));
    }
    {
        const Using capped({{true, false}, {40, std::chrono::seconds(3)}});
        save(L"project-capped-760x500", pageOf(project, 760, 500));
        save(L"project-capped-end", pageOf(project, 760, 500, 1'000'000));
    }
}
}
