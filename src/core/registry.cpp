#include "core.h"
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
    if (!stat.cbSize.QuadPart || stat.cbSize.QuadPart > 512 * MiB)
        return fail("Empty stream or stream exceeds 512 MiB", E_INVALIDARG);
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
void log(const char* message) noexcept try {
    wchar_t enabled[2]{};
    if (GetEnvironmentVariableW(L"EXPLORER_VISUAL_DEBUG", enabled, 2) != 1 || enabled[0] != L'1') return;
    const auto dir = appDirectory();
    if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        THROW_LAST_ERROR();
    wil::unique_hfile file(CreateFileW((dir + L"\\shell.log").c_str(), FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    THROW_LAST_ERROR_IF(!file);
    auto line = std::format("[{}] {}\r\n", GetCurrentProcessId(), message);
    DWORD written{};
    THROW_IF_WIN32_BOOL_FALSE(WriteFile(file.get(), line.data(), static_cast<DWORD>(line.size()), &written, nullptr));
} CATCH_LOG()

Result<HandlerRegistry> HandlerRegistry::configured() {
    HandlerRegistry registry;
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
std::span<const IFormatHandler* const> HandlerRegistry::handlers() {
    static const IFormatHandler* const all[]{&vectorSvg(), &rasterExt(), &rawExif(), &model3D(), &codeText()};
    return all;
}
std::vector<std::string_view> HandlerRegistry::reserved() {
    return {
#if ENABLE_EXTRA_CODECS
        ".exr",".dds",".pcx",".xcf",".kra",".jxl",
#endif
#if ENABLE_EXTRA_3D
        ".glb",".gltf",".gcode",
#endif
#if ENABLE_EBOOK
        ".epub",".fb2",".cbz",".cbr",".mobi",".prc",".azw",".azw3",".djvu",".odt",".ods",
#endif
    };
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
    const size_t limit = h == &codeText() ? 2 * MiB : h == &vectorSvg() ? 4 * MiB : maxInput;
    if (h != &rawExif() && n > limit) return fail("Format size limit exceeded", E_INVALIDARG);
    auto bytes = stream->read(0, h == &rawExif() ? (std::min<uint64_t>)(n, 65536) : n);
    if (!bytes) return std::unexpected(bytes.error());
    if (!h->probe(ext, *bytes)) return fail("Content does not match extension", WINCODEC_ERR_UNKNOWNIMAGEFORMAT);
    return Document{std::move(ext), std::move(stream), std::move(*bytes), h, language};
}
}
