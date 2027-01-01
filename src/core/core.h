#pragma once
#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <wil/com.h>
#include <wil/resource.h>
#include <wil/result.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace eve {
using namespace std::literals;
using Bytes = std::span<const std::byte>;
using Buffer = std::vector<std::byte>;
struct ExtError {
    HRESULT hr;
    std::string message;
};
template<class T> using Result = std::expected<T, ExtError>;
inline auto fail(std::string message, HRESULT hr = WINCODEC_ERR_BADIMAGE) {
    return std::unexpected(ExtError{hr, std::move(message)});
}
inline constexpr size_t MiB = 1024 * 1024;
inline constexpr size_t maxInput = 32 * MiB, maxPixels = 16 * MiB;
inline constexpr UINT maxSide = 2048;
inline std::string_view chars(Bytes b) {
    return {reinterpret_cast<const char*>(b.data()), b.size()};
}
inline unsigned octet(Bytes b, size_t i) { return std::to_integer<unsigned>(b[i]); }
inline uint32_t number(Bytes b, size_t i, size_t count, bool little = false) {
    if (i > b.size() || count > b.size() - i || count > 4) THROW_HR(WINCODEC_ERR_BADIMAGE);
    uint32_t n = 0;
    for (size_t j = 0; j < count; ++j)
        n = (n << 8) | octet(b, i + (little ? count - j - 1 : j));
    return n;
}
inline bool validImage(UINT w, UINT h) {
    return w && h && w <= 32768 && h <= 32768 && uint64_t(w) * h <= maxPixels;
}

struct IByteStream {
    virtual ~IByteStream() = default;
    [[nodiscard]] virtual uint64_t size() const = 0;
    [[nodiscard]] virtual Result<Buffer> read(uint64_t offset, size_t length) const = 0;
    [[nodiscard]] virtual wil::com_ptr<IStream> rewind() const = 0;
    static Result<std::shared_ptr<IByteStream>> fromCom(IStream* stream);
    static Result<std::shared_ptr<IByteStream>> fromFile(const wchar_t* path);
    static Result<std::shared_ptr<IByteStream>> fromMemory(Bytes data);
};

struct Properties {
    std::wstring comment;
    UINT width{}, height{}, channels{};
    size_t vertices{}, triangles{}, lines{}, columns{};
    std::wstring encoding{};
};
struct Bitmap {
    wil::unique_hbitmap handle;
    UINT width, height;
    BYTE* bits;
};
struct IFormatHandler;
struct Language {
    LANGID id = GetUserDefaultUILanguage();
    [[nodiscard]] bool french() const noexcept { return PRIMARYLANGID(id) == LANG_FRENCH; }
    [[nodiscard]] std::wstring locale() const;
    [[nodiscard]] std::wstring_view text(std::wstring_view english) const noexcept;
    [[nodiscard]] static Result<Language> parse(std::string_view name);
};
struct Document {
    std::string extension;
    std::shared_ptr<IByteStream> stream;
    Buffer data;
    const IFormatHandler* handler;
    Language language;
};
struct IFormatHandler {
    virtual ~IFormatHandler() = default;
    [[nodiscard]] virtual std::string_view name() const noexcept = 0;
    [[nodiscard]] virtual std::span<const std::string_view> extensions() const noexcept = 0;
    [[nodiscard]] virtual bool probe(std::string_view ext, Bytes prefix) const = 0;
    [[nodiscard]] virtual Result<Bitmap> render_thumbnail(const Document&, UINT side) const = 0;
    [[nodiscard]] virtual Result<Bitmap> render_preview(const Document& doc, UINT side) const {
        return render_thumbnail(doc, side);
    }
    [[nodiscard]] virtual Result<Properties> read_properties(const Document&) const = 0;
};
const IFormatHandler& vectorSvg();
const IFormatHandler& rasterExt();
const IFormatHandler& rawExif();
const IFormatHandler& model3D();
const IFormatHandler& codeText();

class HandlerRegistry {
    std::vector<std::string> disabled_;
public:
    Language language;
    static constexpr std::string_view kWindowsNativeBlocklist[]{
        ".zip",".rar",".7z",".tar",".gz",".tgz",".bz2",".tbz2",".xz",".txz",".zst",".tzst",
        ".cab",".iso",".lzh",".lha",".jpg",".jpeg",".png",".bmp",".dib",".gif",".tif",".tiff",
        ".ico",".webp",".jxr",".wdp",".hdp",".txt",".rtf",".pdf",".xps",".oxps",".html",
        ".htm",".mht",".mhtml",".xml",".ini",".log",".ttf",".otf",".ttc",".fon"
    };
    [[nodiscard]] static Result<HandlerRegistry> configured();
    [[nodiscard]] static std::string extensionOf(std::wstring_view path);
    [[nodiscard]] static bool blocked(std::string_view extension);
    [[nodiscard]] static std::span<const IFormatHandler* const> handlers();
    [[nodiscard]] static std::vector<std::string_view> reserved();
    [[nodiscard]] const IFormatHandler* lookup(std::string_view extension) const;
    [[nodiscard]] Result<Document> open(std::string extension, std::shared_ptr<IByteStream> stream) const;
};
std::wstring appDirectory();
void log(const char* message) noexcept;
}
