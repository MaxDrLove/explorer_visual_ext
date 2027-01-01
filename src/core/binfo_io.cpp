#include "binfo_io.h"
#include <cmath>

namespace eve::binfo::detail {
std::string_view Blob::cstring(uint64_t at, size_t limit) const noexcept {
    if (at >= data_.size()) return {};
    const auto available = static_cast<size_t>(std::min<uint64_t>(limit, data_.size() - at));
    const char* start = reinterpret_cast<const char*>(data_.data()) + at;
    const void* end = std::memchr(start, 0, available);
    return {start, end ? static_cast<size_t>(static_cast<const char*>(end) - start) : available};
}

std::string Blob::clipped(uint64_t at, size_t limit) const {
    const auto text = cstring(at, limit + 1);
    if (text.size() <= limit) return std::string(text);
    // Cut before a partial UTF-8 sequence, or valid UTF-8 would be read as Latin-1.
    size_t end = limit;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
    return std::string(text.substr(0, end)) + "\xE2\x80\xA6";
}

Reader::Reader(const IByteStream& stream, uint64_t size, Bytes head, ULONGLONG budget)
    : stream_(stream), size_(size), started_(GetTickCount64()), budget_(budget) {
    head = head.first(static_cast<size_t>(std::min<uint64_t>(head.size(), size)));
    for (uint64_t index = 0; (index + 1) * chunkSize <= head.size(); ++index) {
        const auto part = head.subspan(static_cast<size_t>(index * chunkSize), chunkSize);
        chunks_.emplace(index, Buffer(part.begin(), part.end()));
    }
    // A short file held whole in `head` has a last, partial chunk too.
    if (head.size() == size && head.size() % chunkSize) {
        const auto index = head.size() / chunkSize;
        const auto part = head.subspan(static_cast<size_t>(index * chunkSize));
        chunks_.emplace(index, Buffer(part.begin(), part.end()));
    }
}

bool Reader::expired() noexcept {
    if (GetTickCount64() - started_ > budget_) cut_ = true;
    return cut_;
}

bool Reader::spend(uint64_t bytes) noexcept {
    if (bytes > readBudget - std::min(fetched_, readBudget) || GetTickCount64() - started_ > budget_) {
        cut_ = true;
        return false;
    }
    fetched_ += bytes;
    return true;
}

const Buffer* Reader::chunk(uint64_t index) {
    auto found = chunks_.find(index);
    if (found == chunks_.end()) {
        const uint64_t start = index * chunkSize;
        Buffer data;
        if (start < size_) {
            const auto length = static_cast<size_t>(std::min<uint64_t>(chunkSize, size_ - start));
            if (spend(length)) {
                auto result = stream_.read(start, length);
                if (result && result->size() == length) data = std::move(*result);
                else cut_ = true;
            }
        }
        // Failures are remembered too, so a bad range is asked for once.
        found = chunks_.emplace(index, std::move(data)).first;
    }
    return found->second.empty() ? nullptr : &found->second;
}

Blob Reader::read(uint64_t offset, size_t length) {
    if (offset >= size_ || !length) return {};
    length = static_cast<size_t>(std::min<uint64_t>({length, size_ - offset, oneRead}));
    Buffer out;
    out.reserve(length);
    for (uint64_t at = offset, end = offset + length; at < end;) {
        const Buffer* data = chunk(at / chunkSize);
        if (!data) break;
        const auto from = static_cast<size_t>(at % chunkSize);
        if (from >= data->size()) break;
        const auto take = static_cast<size_t>(std::min<uint64_t>(data->size() - from, end - at));
        out.insert(out.end(), data->begin() + from, data->begin() + from + take);
        at += take;
    }
    return Blob(std::move(out));
}

bool Reader::cached(uint64_t offset, uint64_t length) const noexcept {
    for (uint64_t index = offset / chunkSize; index * chunkSize < offset + length; ++index) {
        const auto found = chunks_.find(index);
        if (found == chunks_.end() || found->second.empty()) return false;
    }
    return true;
}

Blob Reader::sample(uint64_t offset, size_t length) {
    if (offset >= size_ || !length) return {};
    length = static_cast<size_t>(std::min<uint64_t>({length, size_ - offset, oneRead}));
    if (cached(offset, length)) return read(offset, length);
    if (!spend(length)) return {};
    auto result = stream_.read(offset, length);
    if (!result || result->size() != length) {
        cut_ = true;
        return {};
    }
    return Blob(std::move(*result));
}

std::wstring Words::fill(std::wstring_view english, std::initializer_list<std::wstring_view> values) const {
    const auto text = language_.text(english);
    std::wstring out;
    auto next = values.begin();
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'{' && i + 1 < text.size() && text[i + 1] == L'}') {
            if (next != values.end()) out += *next++;
            ++i;
        } else {
            out += text[i];
        }
    }
    return out;
}

std::wstring Words::number(uint64_t value) const {
    const auto digits = std::to_wstring(value);
    const wchar_t separator = language_.french() ? L'\u00a0' : L',';
    std::wstring out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i && (digits.size() - i) % 3 == 0) out += separator;
        out += digits[i];
    }
    return out;
}

std::wstring Words::size(uint64_t bytes) const {
    const bool one = bytes == 1 || (bytes == 0 && language_.french());
    return number(bytes) + L' ' + t(one ? L"byte" : L"bytes");
}

std::wstring Words::decimal(double value, int places) const {
    auto text = std::format(L"{:.{}f}", value, places);
    if (language_.french()) std::ranges::replace(text, L'.', L',');
    return text;
}

// Tables call this once per row, and std::format is slow enough in debug builds to matter there.
std::wstring hexRaw(uint64_t value, int digits) {
    std::wstring out;
    do {
        out += L"0123456789ABCDEF"[value & 15];
        value >>= 4;
    } while (value);
    while (out.size() < static_cast<size_t>(std::max(digits, 0))) out += L'0';
    std::ranges::reverse(out);
    return out;
}
std::wstring hex(uint64_t value, int digits) { return L"0x" + hexRaw(value, digits); }

std::wstring utc(int64_t seconds) {
    // Days since 1970-01-01 to a civil date (proleptic Gregorian), after Howard Hinnant's algorithm.
    int64_t days = seconds / 86400, rest = seconds % 86400;
    if (rest < 0) {
        rest += 86400;
        --days;
    }
    days += 719468;
    const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const int64_t dayOfEra = days - era * 146097;
    const int64_t yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365;
    const int64_t dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
    const int64_t shifted = (5 * dayOfYear + 2) / 153;
    const int64_t day = dayOfYear - (153 * shifted + 2) / 5 + 1;
    const int64_t month = shifted < 10 ? shifted + 3 : shifted - 9;
    const int64_t year = yearOfEra + era * 400 + (month <= 2);
    return std::format(L"{:04}-{:02}-{:02} {:02}:{:02}:{:02} UTC", year, month, day, rest / 3600, rest % 3600 / 60, rest % 60);
}

namespace {
bool dropped(wchar_t c) noexcept {
    return (c >= 0x200b && c <= 0x200f) || (c >= 0x202a && c <= 0x202e) || (c >= 0x2060 && c <= 0x2064) ||
           (c >= 0x2066 && c <= 0x2069) || c == 0xfeff || (c >= 0xfff9 && c <= 0xfffb);
}
}

std::wstring clean(std::wstring_view text, size_t max) {
    std::wstring out;
    out.reserve(std::min(text.size(), max));
    size_t i = 0;
    for (; i < text.size() && out.size() < max; ++i) {
        const wchar_t c = text[i];
        if (c >= 0xd800 && c <= 0xdbff) {
            if (i + 1 < text.size() && text[i + 1] >= 0xdc00 && text[i + 1] <= 0xdfff && out.size() + 2 <= max) {
                out += c;
                out += text[++i];
            } else {
                out += L'\ufffd';
            }
        } else if (c >= 0xdc00 && c <= 0xdfff) {
            out += L'\ufffd';
        } else if (c < 0x20 || (c >= 0x7f && c <= 0x9f)) {
            out += L' ';
        } else if (!dropped(c)) {
            out += c;
        }
    }
    const bool clipped = i < text.size();
    while (!out.empty() && out.back() == L' ') out.pop_back();
    const auto start = out.find_first_not_of(L' ');
    out.erase(0, start == std::wstring::npos ? out.size() : start);
    if (clipped && max > 1) {
        if (out.size() >= max) out.resize(max - 1);
        if (!out.empty() && out.back() >= 0xd800 && out.back() <= 0xdbff) out.pop_back();
        out += L'…';
    }
    return out;
}

std::wstring ansi(std::string_view bytes, size_t max) {
    const bool clipped = bytes.size() > max * 4;
    if (clipped) {
        // Cut on a character boundary, or valid UTF-8 would look like Latin-1.
        size_t end = max * 4;
        while (end > 0 && (static_cast<unsigned char>(bytes[end - 1]) & 0xc0) == 0x80) --end;
        if (end > 0 && static_cast<unsigned char>(bytes[end - 1]) >= 0xc0) --end;
        bytes = bytes.substr(0, end);
    }
    std::wstring wide;
    const bool ascii = std::ranges::all_of(bytes, [](char c) { return static_cast<unsigned char>(c) < 0x80; });
    if (!ascii) {
        const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
        if (needed > 0) {
            wide.resize(static_cast<size_t>(needed));
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), wide.data(), needed);
        } else {
            for (const char c : bytes) wide += static_cast<wchar_t>(static_cast<unsigned char>(c));
        }
    } else {
        for (const char c : bytes) wide += static_cast<wchar_t>(c);
    }
    if (clipped) wide += L'…';
    return clean(wide, max);
}

std::wstring utf16(Bytes bytes, bool bigEndian, size_t max) {
    std::wstring wide;
    wide.reserve(std::min(bytes.size() / 2, max * 2));
    for (size_t i = 0; i + 1 < bytes.size() && wide.size() < max * 2; i += 2) {
        const unsigned lo = std::to_integer<unsigned>(bytes[i]), hi = std::to_integer<unsigned>(bytes[i + 1]);
        const auto unit = static_cast<wchar_t>(bigEndian ? (lo << 8 | hi) : (hi << 8 | lo));
        if (unit == 0) break;
        wide += unit;
    }
    return clean(wide, max);
}

double entropy(Bytes data) noexcept {
    if (data.empty()) return 0;
    std::array<uint32_t, 256> counts{};
    for (const auto b : data) ++counts[std::to_integer<unsigned>(b)];
    double bits = 0;
    const double total = static_cast<double>(data.size());
    for (const auto count : counts) {
        if (!count) continue;
        const double p = count / total;
        bits -= p * std::log2(p);
    }
    return bits;
}

std::wstring join(const std::vector<std::wstring>& parts, std::wstring_view separator) {
    std::wstring out;
    for (const auto& part : parts) {
        if (!out.empty()) out += separator;
        out += part;
    }
    return out;
}
}
