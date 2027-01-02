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
    size_t vertices{}, triangles{}, lines{}, columns{}, files{}, folders{};
    uint64_t bytes{};
    std::wstring encoding{};
    // Extra label/value pairs shown by `eve-cli info` (title, author, layers, ...).
    std::vector<std::pair<std::wstring, std::wstring>> details{};
};
struct Bitmap {
    wil::unique_hbitmap handle;
    UINT width, height;
    BYTE* bits;
};
// A clickable area of a preview page: `area` in bitmap pixels, `target` an http, https or mailto address.
struct PreviewLink {
    RECT area;
    std::wstring target;
};
// What the player of an audio or video preview is doing. The Preview pane's player writes it into Document::media and the
// page drawing reads it, so the transport bar always shows the real state.
enum class PlayerMode { idle, loading, playing, paused, ended, failed };
struct MediaState {
    PlayerMode mode = PlayerMode::idle;
    double position{}, duration{};   // seconds; a duration of 0 is unknown
    double volume = 1;               // 0..1
    bool muted{};
    bool playable = true;            // false when Windows has no decoder for this file, so there is nothing to play
};
// The transport controls of a media page, in bitmap pixels (like links). `seek` and `volume` are sliders: a point along
// the area's width is a fraction of the whole.
enum class ControlKind { play, seek, volume, mute };
struct PreviewControl {
    RECT area;
    ControlKind kind;
};
// One screenful of a scrollable preview. `total == 0` means the content fits or cannot scroll.
struct PreviewPage {
    Bitmap bitmap;
    size_t first{}, visible{}, total{};
    std::vector<PreviewLink> links{};        // the links on the page; only the rich document previews have any
    std::vector<PreviewControl> controls{};  // the transport controls of an audio or video page
    RECT video{};                            // where the live video picture goes (empty: audio or a still page)
};
// Only http, https and mailto addresses (at most 2048 characters, no blanks or control characters) are ever opened
// from a preview; anything else in a document is shown but inert.
[[nodiscard]] bool isOpenableLink(std::wstring_view url) noexcept;
struct IFormatHandler;
// Colour scheme of the drawn pages. The default is a white, professional light page; `automatic` follows Windows' app
// theme and `dark` forces the dark palette. Set from config.json ("theme") by HandlerRegistry::configured().
enum class Theme { light, dark, automatic };
void setTheme(Theme theme) noexcept;
struct Language {
    LANGID id = GetUserDefaultUILanguage();
    [[nodiscard]] bool french() const noexcept { return PRIMARYLANGID(id) == LANG_FRENCH; }
    [[nodiscard]] std::wstring locale() const;
    [[nodiscard]] std::wstring_view text(std::wstring_view english) const noexcept;
    [[nodiscard]] static Result<Language> parse(std::string_view name);
    // English -> French pairs, exposed so tests can reject duplicate or empty entries.
    [[nodiscard]] static std::span<const std::pair<std::wstring_view, std::wstring_view>> translations() noexcept;
};
// Size in pixels of the window a preview is drawn for, and its DPI. Zero size means unknown: the page is then a square.
struct Viewport {
    UINT width{}, height{}, dpi = 96;
};
struct Document {
    std::string extension;
    std::shared_ptr<IByteStream> stream;
    Buffer data;
    const IFormatHandler* handler;
    Language language;
    // Lets a handler keep a parsed structure between the renders of one document (scrolling re-renders).
    mutable std::shared_ptr<void> cache;
    // A second slot for handlers that keep two models of one document (the card of its metadata and the content).
    mutable std::shared_ptr<void> content;
    // Set by the Preview pane before each render; handlers that draw rectangular pages read it through pageSize().
    mutable Viewport view;
    // The player's state for the media handler's transport bar; nothing else reads it.
    mutable MediaState media;
};
// The page a preview is drawn on: the pane's own rectangle when the shell supplied one, otherwise a `side` square.
// Thumbnails always pass view == 0, so they stay square.
[[nodiscard]] inline Viewport pageSize(const Document& doc, UINT side) noexcept {
    const UINT dpi = std::clamp<UINT>(doc.view.dpi ? doc.view.dpi : 96, 48, 480);
    if (!doc.view.width || !doc.view.height) return {side, side, dpi};
    return {std::clamp<UINT>(doc.view.width, 240, maxSide), std::clamp<UINT>(doc.view.height, 160, maxSide), dpi};
}
struct IFormatHandler {
    virtual ~IFormatHandler() = default;
    [[nodiscard]] virtual std::string_view name() const noexcept = 0;
    [[nodiscard]] virtual std::span<const std::string_view> extensions() const noexcept = 0;
    [[nodiscard]] virtual bool probe(std::string_view ext, Bytes prefix) const = 0;
    // Range readers inspect a bounded prefix and pull the rest on demand from Document::stream.
    [[nodiscard]] virtual bool range_read() const noexcept { return false; }
    // Whole-file readers refuse larger inputs; range readers are bounded by their own reads instead.
    [[nodiscard]] virtual uint64_t max_size() const noexcept { return maxInput; }
    [[nodiscard]] virtual Result<Bitmap> render_thumbnail(const Document&, UINT side) const = 0;
    [[nodiscard]] virtual Result<Bitmap> render_preview(const Document& doc, UINT side) const {
        return render_thumbnail(doc, side);
    }
    // Scrollable previews override this (`first` is a row index) and return the visible/total row counts.
    [[nodiscard]] virtual Result<PreviewPage> render_preview_page(const Document& doc, UINT side, size_t) const {
        auto bitmap = render_preview(doc, side);
        if (!bitmap) return std::unexpected(bitmap.error());
        return PreviewPage{std::move(*bitmap)};
    }
    [[nodiscard]] virtual Result<Properties> read_properties(const Document&) const = 0;
    // The text the Preview pane puts on the clipboard for Ctrl+C: the whole document as plain text. Formats without
    // text, and documents the preview only shows the start of, fail instead of copying a part.
    [[nodiscard]] virtual Result<std::wstring> extract_text(const Document&) const {
        return fail("This preview has no text to copy", E_NOTIMPL);
    }
};
const IFormatHandler& vectorSvg();
const IFormatHandler& rasterExt();
const IFormatHandler& rawExif();
const IFormatHandler& model3D();
const IFormatHandler& codeText();
const IFormatHandler& archiveList();
const IFormatHandler& iconFile();
const IFormatHandler& structuredDoc();
const IFormatHandler& packedArchive();
const IFormatHandler& compressedStream();
const IFormatHandler& zipImage();
const IFormatHandler& binaryThumb();
const IFormatHandler& paletteFile();
const IFormatHandler& fontFile();
const IFormatHandler& dataFile();
const IFormatHandler& richDocument();   // .md .markdown .html .htm: formatted, script-free rendering
const IFormatHandler& spreadsheet();    // .xlsx .xlsm .xltx .xltm
const IFormatHandler& dataDump();       // .dat .bin and the binary formats with a header report (PE files, EOT fonts)
const IFormatHandler& helpFile();       // .chm: compiled HTML Help books (table of contents)
const IFormatHandler& mediaFile();      // audio and video: poster or cover, facts and the play controls
const IFormatHandler& googleDocument(); // .gdoc .gsheet .gslides ...: Google Drive's pointer files
const IFormatHandler& sketchUp();       // .skp: the model's embedded thumbnail
const IFormatHandler& officeDocument(); // Word and PowerPoint packages: the text, tables, pictures and slides
// Optional groups: declared always, defined (and registered) only when their CMake option is ON.
const IFormatHandler& systemCodec();    // ENABLE_EXTRA_CODECS
const IFormatHandler& rasterExtra();    // ENABLE_EXTRA_CODECS
const IFormatHandler& postScript();     // ENABLE_EXTRA_CODECS
const IFormatHandler& paintApp();       // ENABLE_EXTRA_CODECS
const IFormatHandler& model3DExtra();   // ENABLE_EXTRA_3D
const IFormatHandler& sceneGraph();     // ENABLE_EXTRA_3D
const IFormatHandler& cadToolpath();    // ENABLE_EXTRA_3D
const IFormatHandler& bookDocument();   // ENABLE_EBOOK
const IFormatHandler& comicBook();      // ENABLE_EBOOK

class HandlerRegistry {
    std::vector<std::string> disabled_;
public:
    Language language;
    Theme theme = Theme::light;
    bool folders = true;   // config.json "folders": false turns the folder preview off
    // Windows 11 already thumbnails, previews and icons these formats. Archives left the list because Explorer shows
    // no contents for them, .html/.htm because its preview pane only shows their source text, .txt/.ini because its
    // plain previewer has no line numbers, colors or wrapping, and .rtf because its previewer ignores the pane size;
    // those extensions are registered for the preview pane only (see kPreviewOnly).
    static constexpr std::string_view kWindowsNativeBlocklist[]{
        ".jpg",".jpeg",".png",".bmp",".dib",".gif",".tif",".tiff",
        ".webp",".jxr",".wdp",".hdp",".pdf",".xps",".oxps",
        ".mht",".mhtml",".xml",".log",".ttf",".otf",".ttc",".fon"
    };
    // Native archives (the preview pane lists their folders and files), web pages and rich text (the preview pane
    // renders them), plain text and INI files (the preview pane draws them like source code), Remote Desktop connection
    // files, Excel workbooks (a grid), binary and program files (a hex dump with the PE or EOT header report), and
    // compiled help books (their table of contents): thumbnails and icons stay Windows' (or the owning application's).
    static constexpr std::string_view kPreviewOnly[]{
        ".zip",".rar",".7z",".tar",".gz",".tgz",".bz2",".tbz2",".xz",".txz",".zst",".tzst",
        ".cab",".iso",".lzh",".lha",".html",".htm",".xhtml",".xht",".rtf",".txt",".ini",".rdp",".url",
        ".xlsx",".xlsm",".xltx",".xltm",".dat",".bin",
        ".exe",".dll",".sys",".ocx",".scr",".cpl",".efi",".drv",".eot",".eot_",".chm"
    };
    [[nodiscard]] static bool previewOnly(std::string_view extension);
    // Preview-pane handlers that are deliberately taken over from whatever Windows, Office or another product registers
    // for these extensions (the registration remembers what it replaced and unregistering puts it back). Any other
    // extension only gets a free slot, or one that holds Windows' generic text previewer.
    static constexpr std::string_view kPreviewTakeover[]{
        ".md",".markdown",".html",".htm",".xhtml",".xht",".rtf",".xlsx",".xlsm",".xltx",".xltm",".chm"
    };
    [[nodiscard]] static bool takesOverPreview(std::string_view extension);
    // Extensions whose thumbnail is deliberately taken over from an existing system or third-party
    // provider so every thumbnail carries the same file-type badge as a PDF. Nothing else may override.
    static constexpr std::string_view kThumbnailOverrides[]{".svg",".svgz",".ico",".cur"};
    [[nodiscard]] static bool overrides(std::string_view extension);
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
