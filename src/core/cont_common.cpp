#include "cont_common.h"
#include "archive_tree.h"
#include "graphics.h"
#include <cmath>

namespace eve::cont {
namespace {
constexpr uint64_t keptRead = 4 * MiB;
}

Buffer Ranged::readUpTo(uint64_t offset, size_t length) {
    if (offset >= size_) return {};
    return read(offset, static_cast<size_t>(std::min<uint64_t>(length, size_ - offset)));
}

Buffer Ranged::read(uint64_t offset, size_t length) {
    if (offset > size_ || length > size_ - offset) raise("Truncated file");
    if (!length) return {};
    if (length > maxInput) raise("Read limit exceeded");
    if (offset >= start_ && offset - start_ <= window_.size() && length <= window_.size() - (offset - start_)) {
        const auto from = window_.begin() + static_cast<ptrdiff_t>(offset - start_);
        return Buffer(from, from + static_cast<ptrdiff_t>(length));
    }
    const uint64_t want = length > ahead_ ? length : std::min<uint64_t>(size_ - offset, ahead_);
    if (want > limit_ - spent_) raise("Read limit exceeded");
    spent_ += want;
    auto got = stream_.read(offset, static_cast<size_t>(want));
    if (!got) raise(got.error().message, got.error().hr);
    if (got->size() < length) raise("Truncated file");
    if (want > keptRead) {
        got->resize(length);
        return std::move(*got);
    }
    window_ = std::move(*got);
    start_ = offset;
    return Buffer(window_.begin(), window_.begin() + static_cast<ptrdiff_t>(length));
}

namespace {
std::wstring tidy(std::wstring text, size_t limit) {
    const auto first = text.find_first_not_of(L" ?");
    const auto last = text.find_last_not_of(L" ?");
    text = first == text.npos ? std::wstring() : text.substr(first, last - first + 1);
    if (text.size() > limit) {
        text.resize(limit);
        if (IS_HIGH_SURROGATE(text.back())) text.pop_back();
        text += L'\u2026';
    }
    return text;
}
}

std::wstring clean(std::string_view raw, size_t limit) {
    raw = raw.substr(0, raw.find('\0'));
    size_t cut = std::min(raw.size(), limit * 4);
    while (cut && cut < raw.size() && (static_cast<unsigned char>(raw[cut]) & 0xC0) == 0x80) --cut;
    return tidy(archive::decodeName(raw.substr(0, cut), 1252), limit);
}

std::wstring clean(std::wstring_view raw, size_t limit) {
    raw = raw.substr(0, std::min(raw.find(L'\0'), limit * 2));
    std::wstring text(raw);
    // Same disguises as archive::decodeName removes from narrow text.
    for (auto& c : text)
        if (c < 0x20 || c == 0x7f || c == 0x061c || c == 0x200e || c == 0x200f || (c >= 0x202a && c <= 0x202e) ||
            (c >= 0x2066 && c <= 0x2069))
            c = L'?';
    return tidy(std::move(text), limit);
}

std::wstring decimal(double value, int digits) {
    if (!std::isfinite(value)) return {};
    auto text = std::format(L"{:.{}f}", value, digits);
    if (text.find(L'.') != text.npos) {
        while (text.back() == L'0') text.pop_back();
        if (text.back() == L'.') text.pop_back();
    }
    return text;
}

wil::com_ptr<IWICBitmapSource> rgbaBitmap(std::span<const BYTE> pixels, UINT width, UINT height) {
    const size_t bytes = size_t(width) * height * 4;
    if (!validImage(width, height) || pixels.size() < bytes) THROW_HR(WINCODEC_ERR_BADIMAGE);
    wil::com_ptr<IWICBitmap> bitmap;
    THROW_IF_FAILED(imaging()->CreateBitmapFromMemory(width, height, GUID_WICPixelFormat32bppRGBA, width * 4,
        static_cast<UINT>(bytes), const_cast<BYTE*>(pixels.data()), bitmap.put()));
    return bitmap.query<IWICBitmapSource>();
}

Result<Bitmap> render(const Document& doc, UINT side, bool preview, const Info& info,
                      const wil::com_ptr<IWICBitmapSource>& image) {
    CardSpec card{.title = info.title, .image = image};
    for (const auto& row : info.rows) card.rows.push_back({std::wstring(doc.language.text(row.label)), row.value});
    auto drawn = drawCard(doc, side, preview, card);
    if (drawn || !image) return drawn;
    // A picture whose header reads fine but whose pixels do not leaves the card and the facts instead of nothing.
    card.image = nullptr;
    card.rows.insert(card.rows.begin(), CardRow{std::wstring(doc.language.text(L"Note")),
                                                std::wstring(doc.language.text(L"The thumbnail cannot be read"))});
    return drawCard(doc, side, preview, card);
}

Properties properties(const Document&, const Info& info) {
    Properties out{.comment = info.comment.empty() ? info.summary : info.comment,
                   .width = info.width, .height = info.height, .channels = info.channels};
    for (const auto& row : info.rows) out.details.emplace_back(row.label, row.value);
    for (const auto& row : info.more) out.details.emplace_back(row.label, row.value);
    return out;
}
}
