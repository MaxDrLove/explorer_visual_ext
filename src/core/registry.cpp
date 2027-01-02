#include "core.h"
#include "groups.h"
#include <shlobj.h>
#include <shlwapi.h>
#include <nlohmann/json.hpp>

namespace eve {
namespace {
class ComBytes final : public IByteStream {
    wil::com_ptr<IStream> stream_;
    uint64_t length_;
public:
    ComBytes(IStream* stream, uint64_t length) : stream_(stream), length_(length) {}
    uint64_t size() const override { return length_; }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        if (offset > length_ || length > length_ - offset || length > maxInput)
            return fail("Stream range exceeds limit", E_INVALIDARG);
        LARGE_INTEGER pos{};
        pos.QuadPart = static_cast<LONGLONG>(offset);
        HRESULT hr = stream_->Seek(pos, STREAM_SEEK_SET, nullptr);
        if (FAILED(hr)) return fail("Seek failed", hr);
        Buffer out(length);
        size_t done = 0;
        while (done < length) {
            ULONG n{};
            hr = stream_->Read(out.data() + done, static_cast<ULONG>(length - done), &n);
            if (FAILED(hr) || !n || n > length - done)
                return fail("Short stream read", FAILED(hr) ? hr : STG_E_READFAULT);
            done += n;
        }
        return out;
    }
    wil::com_ptr<IStream> rewind() const override {
        THROW_IF_FAILED(stream_->Seek({}, STREAM_SEEK_SET, nullptr));
        return stream_;
    }
};
std::string lower(std::string_view s) {
    std::string result(s);
    for (auto& c : result) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return result;
}
}

Result<std::shared_ptr<IByteStream>> IByteStream::fromCom(IStream* stream) {
    if (!stream) return fail("Missing stream", E_POINTER);
    STATSTG stat{};
    const auto hr = stream->Stat(&stat, STATFLAG_NONAME);
    if (FAILED(hr)) return fail("Cannot determine stream length", hr);
    // Reads are bounded per call, and whole-file handlers enforce their own size limit in HandlerRegistry::open,
    // so only an empty or absurd length is refused here (archives and disk images are routinely gigabytes).
    if (!stat.cbSize.QuadPart || stat.cbSize.QuadPart > (1ull << 40))
        return fail("Empty stream or stream too large", E_INVALIDARG);
    return std::make_shared<ComBytes>(stream, stat.cbSize.QuadPart);
}
Result<std::shared_ptr<IByteStream>> IByteStream::fromFile(const wchar_t* path) {
    wil::com_ptr<IStream> s;
    const auto hr = SHCreateStreamOnFileEx(path, STGM_READ | STGM_SHARE_DENY_WRITE,
                                          FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, s.put());
    if (FAILED(hr)) return fail("Cannot open file", hr);
    return fromCom(s.get());
}
Result<std::shared_ptr<IByteStream>> IByteStream::fromMemory(Bytes data) {
    if (data.empty() || data.size() > maxInput) return fail("Invalid memory size", E_INVALIDARG);
    wil::com_ptr<IStream> s;
    s.attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(data.data()), static_cast<UINT>(data.size())));
    if (!s) return fail("Cannot create memory stream", E_OUTOFMEMORY);
    return fromCom(s.get());
}

std::wstring appDirectory() {
    wchar_t path[32768];
    const auto n = GetEnvironmentVariableW(L"LOCALAPPDATA", path, ARRAYSIZE(path));
    THROW_LAST_ERROR_IF(!n);
    THROW_HR_IF(E_INVALIDARG, n >= ARRAYSIZE(path));
    return std::wstring(path, n) + L"\\ExplorerVisualExt";
}
namespace {
// Opens the log for appending in `directory`, creating it first. An unwritable place is not an error here.
wil::unique_hfile openLog(std::wstring_view directory) noexcept try {
    const std::wstring dir(directory);
    if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
    return wil::unique_hfile(CreateFileW((dir + L"\\shell.log").c_str(), FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
} catch (...) {
    return {};
}
}
void log(const char* message) noexcept try {
    wchar_t enabled[2]{};
    if (GetEnvironmentVariableW(L"EXPLORER_VISUAL_DEBUG", enabled, 2) != 1 || enabled[0] != L'1') return;
    wil::unique_hfile file;
    try { file = openLog(appDirectory()); } catch (...) {}
    if (!file) {
        // The preview host (prevhost.exe) runs at low integrity and cannot write under %LOCALAPPDATA%; it can use LocalLow.
        wil::unique_cotaskmem_string low;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppDataLow, KF_FLAG_DEFAULT, nullptr, low.put())))
            file = openLog(std::wstring(low.get()) + L"\\ExplorerVisualExt");
    }
    THROW_LAST_ERROR_IF(!file);
    SYSTEMTIME now{};
    GetLocalTime(&now);
    auto line = std::format("[{:02}:{:02}:{:02}.{:03} {}:{}] {}\r\n", now.wHour, now.wMinute, now.wSecond,
                            now.wMilliseconds, GetCurrentProcessId(), GetCurrentThreadId(), message);
    DWORD written{};
    THROW_IF_WIN32_BOOL_FALSE(WriteFile(file.get(), line.data(), static_cast<DWORD>(line.size()), &written, nullptr));
} CATCH_LOG()

Result<HandlerRegistry> HandlerRegistry::configured() {
    HandlerRegistry registry;
    setTheme(registry.theme);
    const auto path = appDirectory() + L"\\config.json";
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        const DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) return registry;
        return fail("Cannot access config.json", HRESULT_FROM_WIN32(e));
    }
    auto file = IByteStream::fromFile(path.c_str());
    if (!file) return std::unexpected(file.error());
    if ((*file)->size() > 65536) return fail("config.json exceeds 64 KiB", E_INVALIDARG);
    auto bytes = (*file)->read(0, (*file)->size());
    if (!bytes) return std::unexpected(bytes.error());
    auto config = nlohmann::json::parse(chars(*bytes), nullptr, false);
    if (!config.is_object()) return fail("Expected an object in config.json", E_INVALIDARG);
    for (auto& [ext, value] : config.items()) {
        if (ext == "language") {
            if (!value.is_string()) return fail("Expected language auto, en or fr", E_INVALIDARG);
            auto language = Language::parse(value.get_ref<const std::string&>());
            if (!language) return std::unexpected(language.error());
            registry.language = *language;
            continue;
        }
        if (ext == "folders") {
            if (!value.is_boolean()) return fail("Expected folders true or false", E_INVALIDARG);
            registry.folders = value.get<bool>();
            continue;
        }
        if (ext == "theme") {
            const auto name = value.is_string() ? value.get<std::string>() : std::string();
            if (name == "light") registry.theme = Theme::light;
            else if (name == "dark") registry.theme = Theme::dark;
            else if (name == "auto") registry.theme = Theme::automatic;
            else return fail("Expected theme light, dark or auto", E_INVALIDARG);
            setTheme(registry.theme);
            continue;
        }
        if (!value.is_boolean() || !registry.lookup(ext))
            return fail("Invalid or forbidden extension setting: " + ext, E_INVALIDARG);
        if (!value.get<bool>()) registry.disabled_.push_back(lower(ext));
    }
    return registry;
}
std::string HandlerRegistry::extensionOf(std::wstring_view path) {
    auto dot = path.rfind(L'.');
    if (dot == path.npos || path.size() - dot > 16) return {};
    auto ext = path.substr(dot);
    std::string result;
    for (auto c : ext) {
        if (c > 127) return {};
        result += static_cast<char>(c);
    }
    return lower(result);
}
bool HandlerRegistry::blocked(std::string_view ext) {
    return std::ranges::contains(kWindowsNativeBlocklist, lower(ext));
}
bool HandlerRegistry::previewOnly(std::string_view ext) {
    const auto e = lower(ext);
    return std::ranges::contains(kPreviewOnly, e) || std::ranges::contains(groups::mediaNative, e);
}
bool HandlerRegistry::takesOverPreview(std::string_view ext) {
    const auto e = lower(ext);
    // The media player replaces the Windows Media Player previewer, and the OpenDocument family is LibreOffice's.
    return std::ranges::contains(kPreviewTakeover, e) || std::ranges::contains(groups::mediaFile, e) ||
           std::ranges::contains(groups::openDocument, e);
}
bool HandlerRegistry::overrides(std::string_view ext) {
    return std::ranges::contains(kThumbnailOverrides, lower(ext));
}
std::span<const IFormatHandler* const> HandlerRegistry::handlers() {
    static const IFormatHandler* const all[]{
        &vectorSvg(), &rasterExt(), &rawExif(), &model3D(), &codeText(), &archiveList(), &iconFile(),
        &structuredDoc(), &packedArchive(), &compressedStream(), &zipImage(), &binaryThumb(), &paletteFile(),
        &fontFile(), &dataFile(), &richDocument(), &spreadsheet(),
        &dataDump(), &helpFile(), &mediaFile(), &googleDocument(), &sketchUp(), &officeDocument(),
#if ENABLE_EXTRA_CODECS
        &systemCodec(), &rasterExtra(), &postScript(), &paintApp(),
#endif
#if ENABLE_EXTRA_3D
        &model3DExtra(), &sceneGraph(), &cadToolpath(),
#endif
#if ENABLE_EBOOK
        &bookDocument(), &comicBook(),
#endif
    };
    return all;
}
// Extensions of option groups that were compiled out: known, but nothing is registered for them.
std::vector<std::string_view> HandlerRegistry::reserved() {
    using List = std::span<const std::string_view>;
    std::vector<std::string_view> names;
    [[maybe_unused]] const auto add = [&](List list) {
        names.insert(names.end(), list.begin(), list.end());
    };
#if !ENABLE_EXTRA_CODECS
    for (const List list : {List(groups::rasterExtra), List(groups::rawExtra), List(groups::systemCodec),
                            List(groups::postScript), List(groups::paintApp), List(groups::clipStudio)}) add(list);
#endif
#if !ENABLE_EXTRA_3D
    add(groups::model3DExtra);
    add(groups::sceneGraph);
    add(groups::cadToolpath);
#endif
#if !ENABLE_EBOOK
    add(groups::bookDocument);
    add(groups::comicBook);
#endif
    return names;
}
const IFormatHandler* HandlerRegistry::lookup(std::string_view extension) const {
    const auto ext = lower(extension);
    if (blocked(ext) || std::ranges::contains(disabled_, ext)) return nullptr;
    for (auto h : handlers()) if (std::ranges::contains(h->extensions(), ext)) return h;
    return nullptr;
}
Result<Document> HandlerRegistry::open(std::string extension, std::shared_ptr<IByteStream> stream) const {
    auto ext = lower(extension);
    auto h = lookup(ext);
    if (!h || !stream) return fail("Unsupported, native or disabled extension", WINCODEC_ERR_UNKNOWNIMAGEFORMAT);
    const auto n = stream->size();
    if (!h->range_read() && n > h->max_size()) return fail("Format size limit exceeded", E_INVALIDARG);
    auto bytes = stream->read(0, h->range_read() ? (std::min<uint64_t>)(n, 65536) : n);
    if (!bytes) return std::unexpected(bytes.error());
    if (!h->probe(ext, *bytes)) return fail("Content does not match extension", WINCODEC_ERR_UNKNOWNIMAGEFORMAT);
    return Document{std::move(ext), std::move(stream), std::move(*bytes), h, language};
}
}
