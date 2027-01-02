#include "doc_common.h"
#include "groups.h"
#include "tools.h"
#include <cstring>

// SketchUp models (.skp, and .skb backups): the thumbnail SketchUp stores in the file, and the version that saved it. The
// model geometry is never read.
namespace eve {
namespace {
constexpr size_t kScan = 8 * MiB;      // the thumbnail sits near the start of the file
constexpr size_t kMaxPicture = 16 * MiB;

bool magic(Bytes b) noexcept {
    return b.size() >= 8 && octet(b, 0) == 0xFF && octet(b, 1) == 0xFE && octet(b, 2) == 0xFF;
}

// "{21.1.332}" sits in the header as UTF-16 text; the version of the file format is its first number.
std::string versionOf(Bytes head) {
    std::string ascii;
    const size_t limit = std::min<size_t>(head.size(), 1024);
    for (size_t i = 0; i + 1 < limit;) {
        const unsigned c = octet(head, i);
        if (c >= 0x20 && c < 0x7f && octet(head, i + 1) == 0) {   // one UTF-16 code unit: the character, then a zero byte
            ascii += static_cast<char>(c);
            i += 2;
        } else {
            if (!ascii.empty() && ascii.back() != '\n') ascii += '\n';
            ++i;
        }
    }
    for (size_t open = ascii.find('{'); open != ascii.npos; open = ascii.find('{', open + 1)) {
        const auto close = ascii.find('}', open);
        if (close == ascii.npos || close - open > 24) continue;
        const auto version = ascii.substr(open + 1, close - open - 1);
        if (!version.empty() && std::ranges::all_of(version, [](char c) { return (c >= '0' && c <= '9') || c == '.'; }) &&
            version[0] != '.')
            return version;
    }
    return {};
}

std::wstring releaseName(const std::string& version) {
    const auto major = doc::count(std::string_view(version).substr(0, version.find('.')));
    if (!major) return {};
    // SketchUp 2013 is file version 13; the releases before it were numbered.
    return *major >= 13 ? std::format(L"SketchUp {}", 2000 + *major) : std::format(L"SketchUp {}", *major);
}

// The PNG that starts at `at`: its chunks are walked to IEND, so a stray signature inside other data is not taken for one.
std::optional<size_t> pngEnd(Bytes data, size_t at) noexcept {
    size_t pos = at + 8;
    bool first = true;
    while (pos <= data.size() && data.size() - pos >= 12) {
        const uint32_t length = number(data, pos, 4);
        const auto type = chars(data.subspan(pos + 4, 4));
        if (first && (type != "IHDR" || length != 13)) return std::nullopt;
        first = false;
        if (length > data.size() - pos - 12) return std::nullopt;
        pos += 12 + length;
        if (pos - at > kMaxPicture) return std::nullopt;
        if (type == "IEND") return pos;
    }
    return std::nullopt;
}

wil::com_ptr<IWICBitmapSource> thumbnailIn(Bytes data) {
    constexpr std::string_view signature("\x89PNG\r\n\x1a\n", 8);
    for (size_t at = 0; at + 8 < data.size();) {
        const void* found = std::memchr(data.data() + at, 0x89, data.size() - at - 8);
        if (!found) break;
        at = static_cast<size_t>(static_cast<const std::byte*>(found) - data.data());
        if (chars(data.subspan(at, 8)) == signature) {
            if (const auto end = pngEnd(data, at)) {
                if (auto picture = decodeImage(data.subspan(at, *end - at))) return *picture;
            }
        }
        ++at;
    }
    return {};
}

Result<doc::Card> build(const Document& doc) {
    return doc::guarded([&]() -> Result<doc::Card> {
        const auto size = doc.stream->size();
        auto read = doc.stream->read(0, static_cast<size_t>(std::min<uint64_t>(size, kScan)));
        if (!read) return std::unexpected(read.error());
        doc::Card card;
        card.heading = std::wstring(doc.language.text(L"SketchUp model"));
        const auto version = versionOf(*read);
        const auto release = releaseName(version);
        card.summary = release.empty() ? std::wstring(doc.language.text(L"SketchUp model")) : release;
        card.add(L"Application", L"SketchUp");
        if (!version.empty())
            card.add(L"Version", release.empty() ? widen(version) : std::format(L"{} ({})", release, widen(version)));
        card.picture = thumbnailIn(*read);
        card.addPictureSize(L"Preview size");
        if (card.picture) {
            UINT w{}, h{};
            if (SUCCEEDED(card.picture->GetSize(&w, &h))) {
                card.width = w;
                card.height = h;
            }
        } else {
            card.add(L"Note", std::wstring(doc.language.text(L"No embedded preview")));
            card.art = {.kind = doc::Artwork::Kind::drawing, .title = L"SketchUp"};
        }
        card.add(L"Size", sizeText(size, doc.language));
        return card;
    });
}

class SketchUpHandler final : public IFormatHandler {
    [[nodiscard]] std::string_view name() const noexcept override { return "SketchUpHandler"; }
    [[nodiscard]] std::span<const std::string_view> extensions() const noexcept override { return groups::sketchUp; }
    [[nodiscard]] bool range_read() const noexcept override { return true; }
    [[nodiscard]] bool probe(std::string_view, Bytes prefix) const override { return magic(prefix); }
    [[nodiscard]] Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        auto card = doc::cachedCard(doc, [&] { return build(doc); });
        if (!card) return std::unexpected(card.error());
        return doc::render(doc, side, false, **card);
    }
    [[nodiscard]] Result<Bitmap> render_preview(const Document& doc, UINT side) const override {
        auto card = doc::cachedCard(doc, [&] { return build(doc); });
        if (!card) return std::unexpected(card.error());
        return doc::render(doc, side, true, **card);
    }
    [[nodiscard]] Result<Properties> read_properties(const Document& doc) const override {
        auto card = doc::cachedCard(doc, [&] { return build(doc); });
        if (!card) return std::unexpected(card.error());
        return doc::properties(doc, **card);
    }
};
}
const IFormatHandler& sketchUp() {
    static const SketchUpHandler handler;
    return handler;
}
}
