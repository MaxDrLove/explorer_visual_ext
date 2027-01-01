#include "data_parquet.h"
#include "data_thrift.h"
#include <algorithm>
#include <bit>

// Decoding of the first rows of flat Parquet columns: page walk, level and value encodings, bounded by byte and time
// budgets. Only whole pages are decoded, from their start, and only as many values as the caller asked for.
namespace eve::data::parquet {
namespace {
using Clock = std::chrono::steady_clock;
constexpr size_t valueKeep = 1024, dictionaryEntries = 1u << 20, headerProbe = 1024, headerMax = 64 * 1024,
                 windowSize = 256 * 1024, levelScan = 1u << 22, pagesPerChunk = 32, stringLimit = 1 * MiB;

uint32_t le32(Bytes b, size_t at) noexcept {
    uint32_t v = 0;
    for (size_t i = 0; i < 4; ++i) v |= static_cast<uint32_t>(octet(b, at + i)) << (8 * i);
    return v;
}
uint64_t le64(Bytes b, size_t at) noexcept {
    return static_cast<uint64_t>(le32(b, at)) | static_cast<uint64_t>(le32(b, at + 4)) << 32;
}

Value integerValue(int64_t v) {
    Value x;
    x.kind = Value::Kind::integer;
    x.integer = v;
    return x;
}
Value booleanValue(bool v) {
    Value x = integerValue(v);
    x.kind = Value::Kind::boolean;
    return x;
}
Value realValue(double v, bool single) {
    Value x;
    x.kind = Value::Kind::real;
    x.real = v;
    x.single = single;
    return x;
}
Value bytesValue(Bytes b) {
    Value x;
    x.kind = Value::Kind::bytes;
    x.size = b.size();
    x.bytes.assign(chars(b.first(std::min(b.size(), valueKeep))));
    return x;
}

// Decoder of the RLE / bit-packed hybrid used for levels and dictionary indices.
class Hybrid {
public:
    Hybrid(Bytes data, unsigned width) noexcept : data_(data), width_(width) {}
    [[nodiscard]] bool next(uint32_t& out) noexcept {
        if (width_ > 32) return false;
        while (left_ == 0)
            if (!header()) return false;
        --left_;
        if (!packed_) {
            out = value_;
            return true;
        }
        const uint64_t bit = index_++ * width_;
        const size_t at = start_ + static_cast<size_t>(bit / 8), shift = bit % 8, need = (shift + width_ + 7) / 8;
        if (at > data_.size() || need > data_.size() - at) return false;
        uint64_t acc = 0;
        for (size_t i = 0; i < need; ++i) acc |= static_cast<uint64_t>(octet(data_, at + i)) << (8 * i);
        out = static_cast<uint32_t>((acc >> shift) & (width_ == 32 ? 0xffffffffu : (1u << width_) - 1));
        return true;
    }

private:
    bool header() noexcept {
        uint64_t h = 0;
        bool done = false;
        for (unsigned shift = 0; shift < 35 && !done; shift += 7) {
            if (pos_ >= data_.size()) return false;
            const auto b = octet(data_, pos_++);
            h |= static_cast<uint64_t>(b & 0x7f) << shift;
            done = !(b & 0x80);
        }
        if (!done) return false;
        if (h & 1) {
            packed_ = true;
            index_ = 0;
            start_ = pos_;
            left_ = static_cast<size_t>(h >> 1) * 8;
            pos_ = std::min<size_t>(data_.size(), pos_ + static_cast<size_t>(h >> 1) * width_);
            return true;
        }
        packed_ = false;
        left_ = static_cast<size_t>(h >> 1);
        const size_t bytes = (width_ + 7) / 8;
        if (bytes > data_.size() - pos_) return false;
        value_ = 0;
        for (size_t i = 0; i < bytes; ++i) value_ |= static_cast<uint32_t>(octet(data_, pos_ + i)) << (8 * i);
        pos_ += bytes;
        return true;
    }
    Bytes data_;
    unsigned width_;
    size_t pos_{}, start_{}, left_{};
    uint64_t index_{};
    uint32_t value_{};
    bool packed_{};
};

uint64_t readBits(Bytes data, uint64_t bit, unsigned width) noexcept {
    uint64_t out = 0;
    for (unsigned got = 0; got < width;) {
        const size_t byte = static_cast<size_t>((bit + got) / 8);
        const unsigned shift = static_cast<unsigned>((bit + got) % 8), take = std::min(8 - shift, width - got);
        out |= ((static_cast<uint64_t>(octet(data, byte)) >> shift) & ((1u << take) - 1)) << got;
        got += take;
    }
    return out;
}

struct Delta {
    std::vector<int64_t> values;
    size_t end{};           // where the whole sequence ends (only when requested)
    bool ok{};
};
// DELTA_BINARY_PACKED: the first `want` values, and optionally the end of the sequence.
Delta deltaBinary(Bytes data, size_t want, bool needEnd) {
    Delta d;
    size_t pos = 0;
    const auto varint = [&](uint64_t& v) {
        v = 0;
        for (unsigned shift = 0; shift < 64; shift += 7) {
            if (pos >= data.size()) return false;
            const auto b = octet(data, pos++);
            v |= static_cast<uint64_t>(b & 0x7f) << shift;
            if (!(b & 0x80)) return true;
        }
        return false;
    };
    const auto zigzag = [](uint64_t v) { return static_cast<int64_t>(v >> 1) ^ -static_cast<int64_t>(v & 1); };
    uint64_t block, minis, total, first;
    if (!varint(block) || !varint(minis) || !varint(total) || !varint(first)) return d;
    if (block == 0 || block % 128 || block > 65536 || minis == 0 || minis > 256 || block % minis ||
        (block / minis) % 32 || total > INT32_MAX)
        return d;
    const size_t per = static_cast<size_t>(block / minis);
    int64_t last = zigzag(first);
    if (total > 0 && want > 0) d.values.push_back(last);
    uint64_t produced = total > 0 ? 1 : 0;
    std::vector<uint8_t> widths(static_cast<size_t>(minis));
    while (produced < total && (needEnd || d.values.size() < want)) {
        uint64_t zz;
        if (!varint(zz)) return d;
        const auto minDelta = static_cast<uint64_t>(zigzag(zz));
        if (widths.size() > data.size() - pos) return d;
        for (size_t i = 0; i < widths.size(); ++i) widths[i] = static_cast<uint8_t>(octet(data, pos + i));
        pos += widths.size();
        for (size_t m = 0; m < widths.size() && produced < total; ++m) {
            const unsigned width = widths[m];
            if (width > 64) return d;
            const size_t count = static_cast<size_t>(std::min<uint64_t>(per, total - produced)),
                         bytes = per * width / 8;
            if (d.values.size() < want) {
                const size_t take = std::min(count, want - d.values.size());
                if (static_cast<uint64_t>(take) * width > static_cast<uint64_t>(data.size() - pos) * 8) return d;
                for (size_t k = 0; k < take; ++k) {
                    last = static_cast<int64_t>(static_cast<uint64_t>(last) + minDelta +
                                                readBits(data, pos * 8 + k * width, width));
                    d.values.push_back(last);
                }
            }
            produced += count;
            pos = std::min(data.size(), pos + bytes);
        }
    }
    d.end = pos;
    d.ok = true;
    return d;
}

struct Column {
    Type type{Type::none};
    int32_t length{};
    bool optional{};
};
size_t fixedWidth(const Column& c) noexcept {
    switch (c.type) {
    case Type::int32:
    case Type::float32: return 4;
    case Type::int64:
    case Type::float64: return 8;
    case Type::int96: return 12;
    case Type::fixed: return c.length > 0 ? static_cast<size_t>(c.length) : 0;
    default: return 0;
    }
}
// One PLAIN value (not booleans, which are bit-packed).
bool plainValue(const Column& c, Bytes data, size_t& pos, Value& out) {
    if (pos > data.size()) return false;
    if (c.type == Type::byteArray) {
        if (data.size() - pos < 4) return false;
        const size_t n = le32(data, pos);
        if (n > data.size() - pos - 4) return false;
        out = bytesValue(data.subspan(pos + 4, n));
        pos += 4 + n;
        return true;
    }
    const size_t w = fixedWidth(c);
    if (w == 0 || w > data.size() - pos) return false;
    switch (c.type) {
    case Type::int32: out = integerValue(static_cast<int32_t>(le32(data, pos))); break;
    case Type::int64: out = integerValue(static_cast<int64_t>(le64(data, pos))); break;
    case Type::float32: out = realValue(std::bit_cast<float>(le32(data, pos)), true); break;
    case Type::float64: out = realValue(std::bit_cast<double>(le64(data, pos)), false); break;
    default: out = bytesValue(data.subspan(pos, w)); break;
    }
    pos += w;
    return true;
}

struct Dictionary {
    Buffer data;
    size_t count{};
    std::vector<uint32_t> offsets;  // BYTE_ARRAY: start of each entry's length prefix
    bool present{};
    [[nodiscard]] bool at(const Column& c, size_t index, Value& out) const {
        if (index >= count) return false;
        size_t pos = c.type == Type::byteArray ? offsets[index] : index * fixedWidth(c);
        return plainValue(c, data, pos, out);
    }
};
bool buildDictionary(const Column& c, Buffer data, size_t count, Dictionary& d) {
    if (count > dictionaryEntries || c.type == Type::boolean) return false;
    d.data = std::move(data);
    d.count = count;
    if (c.type == Type::byteArray) {
        d.offsets.reserve(count);
        size_t pos = 0;
        for (size_t i = 0; i < count; ++i) {
            if (d.data.size() - pos < 4) return false;
            const size_t n = le32(d.data, pos);
            if (n > d.data.size() - pos - 4) return false;
            d.offsets.push_back(static_cast<uint32_t>(pos));
            pos += 4 + n;
        }
    } else {
        const size_t w = fixedWidth(c);
        if (w == 0 || count > d.data.size() / w) return false;
    }
    d.present = true;
    return true;
}

enum class Status { ok, unsupported, corrupt };

// The first `want` of a page's non-null values; `present` is how many the page holds in total.
Status decodeValues(const Column& c, int32_t method, Bytes data, size_t present, size_t want, const Dictionary& dict,
                    std::vector<Value>& out) {
    if (want == 0) return Status::ok;
    switch (method) {
    case encoding::plain: {
        if (c.type == Type::boolean) {
            if ((want + 7) / 8 > data.size()) return Status::corrupt;
            for (size_t i = 0; i < want; ++i) out.push_back(booleanValue((octet(data, i / 8) >> (i % 8)) & 1));
            return Status::ok;
        }
        size_t pos = 0;
        for (size_t i = 0; i < want; ++i) {
            Value v;
            if (!plainValue(c, data, pos, v)) return Status::corrupt;
            out.push_back(std::move(v));
        }
        return Status::ok;
    }
    case encoding::plainDictionary:
    case encoding::rleDictionary: {
        if (!dict.present || data.empty()) return Status::corrupt;
        Hybrid indices(data.subspan(1), octet(data, 0));
        for (size_t i = 0; i < want; ++i) {
            uint32_t index;
            Value v;
            if (!indices.next(index) || !dict.at(c, index, v)) return Status::corrupt;
            out.push_back(std::move(v));
        }
        return Status::ok;
    }
    case encoding::rle: {
        if (c.type != Type::boolean) return Status::unsupported;
        if (data.size() < 4 || le32(data, 0) > data.size() - 4) return Status::corrupt;
        Hybrid bits(data.subspan(4, le32(data, 0)), 1);
        for (size_t i = 0; i < want; ++i) {
            uint32_t bit;
            if (!bits.next(bit)) return Status::corrupt;
            out.push_back(booleanValue(bit != 0));
        }
        return Status::ok;
    }
    case encoding::deltaBinaryPacked: {
        if (c.type != Type::int32 && c.type != Type::int64) return Status::unsupported;
        const auto d = deltaBinary(data, want, false);
        if (!d.ok || d.values.size() < want) return Status::corrupt;
        for (size_t i = 0; i < want; ++i)
            out.push_back(integerValue(c.type == Type::int32 ? static_cast<int32_t>(d.values[i]) : d.values[i]));
        return Status::ok;
    }
    case encoding::deltaLengthByteArray: {
        if (c.type != Type::byteArray) return Status::unsupported;
        const auto lengths = deltaBinary(data, want, true);
        if (!lengths.ok || lengths.values.size() < want) return Status::corrupt;
        size_t pos = lengths.end;
        for (size_t i = 0; i < want; ++i) {
            const auto n = lengths.values[i];
            if (n < 0 || static_cast<uint64_t>(n) > data.size() - pos) return Status::corrupt;
            out.push_back(bytesValue(data.subspan(pos, static_cast<size_t>(n))));
            pos += static_cast<size_t>(n);
        }
        return Status::ok;
    }
    case encoding::deltaByteArray: {
        if (c.type != Type::byteArray) return Status::unsupported;
        const auto prefixes = deltaBinary(data, want, true);
        if (!prefixes.ok || prefixes.values.size() < want) return Status::corrupt;
        const auto suffixes = deltaBinary(data.subspan(prefixes.end), want, true);
        if (!suffixes.ok || suffixes.values.size() < want) return Status::corrupt;
        size_t pos = prefixes.end + suffixes.end;
        std::string previous;
        for (size_t i = 0; i < want; ++i) {
            const auto p = prefixes.values[i], s = suffixes.values[i];
            if (p < 0 || s < 0 || static_cast<uint64_t>(p) > previous.size() ||
                static_cast<uint64_t>(s) > data.size() - pos || previous.size() + static_cast<size_t>(s) > stringLimit)
                return Status::corrupt;
            std::string value = previous.substr(0, static_cast<size_t>(p));
            value.append(chars(data.subspan(pos, static_cast<size_t>(s))));
            pos += static_cast<size_t>(s);
            out.push_back(bytesValue({reinterpret_cast<const std::byte*>(value.data()), value.size()}));
            previous = std::move(value);
        }
        return Status::ok;
    }
    case encoding::byteStreamSplit: {
        const size_t w = fixedWidth(c);
        if (w == 0 || c.type == Type::int96) return Status::unsupported;
        if (present < want || present > data.size() / w) return Status::corrupt;
        Buffer bytes(w);
        for (size_t i = 0; i < want; ++i) {
            for (size_t j = 0; j < w; ++j) bytes[j] = data[j * present + i];
            size_t pos = 0;
            Value v;
            if (!plainValue(c, bytes, pos, v)) return Status::corrupt;
            out.push_back(std::move(v));
        }
        return Status::ok;
    }
    default: return Status::unsupported;
    }
}

struct PageHeader {
    int32_t type{-1}, uncompressed{}, compressed{}, values{}, valueEncoding{}, definitionEncoding{encoding::rle},
        nulls{}, definitionBytes{}, repetitionBytes{};
    bool v2{}, compressedValues{true};
    size_t length{};
};
int32_t clamp32(int64_t v) noexcept { return static_cast<int32_t>(std::clamp<int64_t>(v, -1, INT32_MAX)); }
bool parseHeader(Bytes bytes, PageHeader& h) {
    thrift::Reader t(bytes);
    t.each([&](const thrift::Field& f) {
        int64_t n{};
        switch (f.id) {
        case 1: if (t.read(f, n)) h.type = clamp32(n); break;
        case 2: if (t.read(f, n)) h.uncompressed = clamp32(n); break;
        case 3: if (t.read(f, n)) h.compressed = clamp32(n); break;
        case 5:
        case 7:
        case 8: {
            if (f.type != thrift::record) {
                t.skip(f);
                break;
            }
            const int id = f.id;
            h.v2 = id == 8;
            t.each([&](const thrift::Field& g) {
                int64_t m{};
                if (id == 8 && g.id == 7) {
                    t.read(g, h.compressedValues);
                    return;
                }
                if (!t.read(g, m)) return;
                const auto v = clamp32(m);
                if (g.id == 1) h.values = v;
                else if (id == 8 && g.id == 2) h.nulls = v;
                else if (id == 8 && g.id == 4) h.valueEncoding = v;
                else if (id == 8 && g.id == 5) h.definitionBytes = v;
                else if (id == 8 && g.id == 6) h.repetitionBytes = v;
                else if (id != 8 && g.id == 2) h.valueEncoding = v;
                else if (id == 5 && g.id == 3) h.definitionEncoding = v;
            });
            break;
        }
        default: t.skip(f);
        }
    });
    h.length = t.position();
    return t.good() && h.type >= 0 && h.uncompressed >= 0 && h.compressed >= 0 && h.values >= 0 && h.nulls >= 0 &&
           h.valueEncoding >= 0 && h.definitionEncoding >= 0 && h.definitionBytes >= 0 && h.repetitionBytes >= 0;
}

struct Budget {
    Clock::time_point deadline;
    size_t bytes{};
    bool exhausted{};
    [[nodiscard]] bool expired() const noexcept { return Clock::now() > deadline; }
    bool spend(size_t n) noexcept {
        if (n > bytes) return exhausted = true, false;
        bytes -= n;
        return true;
    }
};

// Ranged reads with a one-window cache, so consecutive small pages cost one read.
class Fetcher {
public:
    Fetcher(const IByteStream& stream, Budget& budget) : stream_(stream), budget_(budget) {}
    [[nodiscard]] uint64_t size() const { return stream_.size(); }
    // `length` bytes at `offset`, or nothing when they are not in the file or the budget is spent. The view stays
    // valid until the next call.
    [[nodiscard]] Bytes get(uint64_t offset, size_t length) {
        const auto end = stream_.size();
        if (offset > end || length > end - offset) return {};
        if (offset >= base_ && offset - base_ + length <= window_.size())
            return Bytes(window_).subspan(static_cast<size_t>(offset - base_), length);
        size_t want = std::max<size_t>(length, static_cast<size_t>(std::min<uint64_t>(windowSize, end - offset)));
        if (want > budget_.bytes) want = length;
        if (!budget_.spend(want)) return {};
        auto read = stream_.read(offset, want);
        if (!read || read->size() != want) return {};
        window_ = std::move(*read);
        base_ = offset;
        return Bytes(window_).first(length);
    }

private:
    const IByteStream& stream_;
    Budget& budget_;
    Buffer window_;
    uint64_t base_{};
};

// Decodes the page that holds up to `need - out.size()` more values of the column.
Sample::State dataPage(const Column& col, const Chunk& chunk, const PageHeader& h, Bytes raw, const Dictionary& dict,
                       size_t need, Budget& budget, std::vector<Value>& out) {
    using State = Sample::State;
    Bytes levels, values;
    Buffer scratch;
    const auto inflate = [&](Bytes in, size_t expected) {
        if (chunk.codec == codec::uncompressed) return in;
        if (!budget.spend(expected)) return Bytes{};
        auto r = decompress(chunk.codec, in, expected);
        if (!r) return Bytes{};
        scratch = std::move(*r);
        return Bytes(scratch);
    };
    if (h.v2) {
        const auto skip = static_cast<size_t>(h.repetitionBytes) + static_cast<size_t>(h.definitionBytes);
        if (skip > raw.size() || static_cast<size_t>(h.uncompressed) < skip) return State::failed;
        if (col.optional) levels = raw.subspan(static_cast<size_t>(h.repetitionBytes), static_cast<size_t>(h.definitionBytes));
        values = raw.subspan(skip);
        if (h.compressedValues && chunk.codec != codec::uncompressed) {
            values = inflate(values, static_cast<size_t>(h.uncompressed) - skip);
            if (values.empty() && h.uncompressed != static_cast<int32_t>(skip)) return State::failed;
        }
    } else {
        const auto body = inflate(raw, static_cast<size_t>(h.uncompressed));
        if (body.empty() && h.uncompressed) return State::failed;
        size_t pos = 0;
        if (col.optional) {
            if (h.definitionEncoding != encoding::rle) return State::encoding;
            if (body.size() < 4 || le32(body, 0) > body.size() - 4) return State::failed;
            levels = body.subspan(4, le32(body, 0));
            pos = 4 + le32(body, 0);
        }
        values = body.subspan(pos);
    }
    const auto total = static_cast<size_t>(h.values);
    const size_t take = std::min(total, need);
    std::vector<uint8_t> defined(take, 1);
    size_t present = take, pagePresent = total;
    if (col.optional) {
        Hybrid bits(levels, 1);
        present = 0;
        for (size_t i = 0; i < take; ++i) {
            uint32_t level;
            if (!bits.next(level)) return State::failed;
            defined[i] = level != 0;
            present += defined[i];
        }
        if (h.valueEncoding == encoding::byteStreamSplit) {
            // Its streams are laid out per page, so the page's full count of present values is needed.
            if (h.v2) pagePresent = total >= static_cast<size_t>(h.nulls) ? total - static_cast<size_t>(h.nulls) : 0;
            else {
                if (total > levelScan) return State::failed;
                pagePresent = present;
                for (size_t i = take; i < total; ++i) {
                    uint32_t level;
                    if (!bits.next(level)) return State::failed;
                    pagePresent += level != 0;
                }
            }
        }
    }
    std::vector<Value> decoded;
    decoded.reserve(present);
    switch (decodeValues(col, h.valueEncoding, values, pagePresent, present, dict, decoded)) {
    case Status::unsupported: return State::encoding;
    case Status::corrupt: return State::failed;
    case Status::ok: break;
    }
    size_t k = 0;
    for (size_t i = 0; i < take; ++i) out.push_back(defined[i] ? std::move(decoded[k++]) : Value{});
    return State::ok;
}

// Walks the pages of one column chunk until `need` values were gathered.
Sample::State chunkValues(Fetcher& fetch, Budget& budget, const Chunk& chunk, const Column& col, size_t need,
                          std::vector<Value>& out) {
    using State = Sample::State;
    if (!codecSupported(chunk.codec)) return State::codec;
    uint64_t pos = static_cast<uint64_t>(std::max<int64_t>(chunk.dataPage, 0));
    if (chunk.dictionaryPage > 0 && static_cast<uint64_t>(chunk.dictionaryPage) < pos)
        pos = static_cast<uint64_t>(chunk.dictionaryPage);
    const uint64_t size = fetch.size(), end = chunk.compressed > 0
        ? std::min<uint64_t>(size, pos + static_cast<uint64_t>(chunk.compressed)) : size;
    if (pos < 4) return State::failed;
    Dictionary dict;
    const size_t goal = out.size() + need;
    for (size_t pages = 0; pages < pagesPerChunk && out.size() < goal && pos < end; ++pages) {
        if (budget.expired()) return State::failed;
        PageHeader h;
        auto head = fetch.get(pos, static_cast<size_t>(std::min<uint64_t>(headerProbe, end - pos)));
        bool parsed = !head.empty() && parseHeader(head, h);
        if (!parsed && head.size() == headerProbe) {
            head = fetch.get(pos, static_cast<size_t>(std::min<uint64_t>(headerMax, end - pos)));
            h = {};
            parsed = !head.empty() && parseHeader(head, h);
        }
        if (!parsed) return State::failed;
        const uint64_t bodyAt = pos + h.length;
        if (static_cast<uint64_t>(h.compressed) > end - std::min(end, bodyAt) ||
            static_cast<size_t>(h.compressed) > pageLimit || static_cast<size_t>(h.uncompressed) > pageLimit)
            return State::failed;
        const auto raw = fetch.get(bodyAt, static_cast<size_t>(h.compressed));
        if (raw.size() != static_cast<size_t>(h.compressed)) return State::failed;
        pos = bodyAt + static_cast<uint64_t>(h.compressed);
        if (h.type == 2) {
            Buffer entries;
            if (chunk.codec == codec::uncompressed) entries.assign(raw.begin(), raw.end());
            else {
                if (!budget.spend(static_cast<size_t>(h.uncompressed))) return State::failed;
                auto r = decompress(chunk.codec, raw, static_cast<size_t>(h.uncompressed));
                if (!r) return State::failed;
                entries = std::move(*r);
            }
            if (!buildDictionary(col, std::move(entries), static_cast<size_t>(h.values), dict)) return State::failed;
        } else if (h.type == 0 || h.type == 3) {
            const auto state = dataPage(col, chunk, h, raw, dict, goal - out.size(), budget, out);
            if (state != State::ok) return state;
        }
    }
    return out.size() >= goal ? State::ok : State::failed;
}
}

Rows sample(const IByteStream& stream, const Metadata& meta, const SampleOptions& options) try {
    using State = Sample::State;
    Rows rows;
    rows.fields.resize(meta.fields.size());
    Budget budget{Clock::now() + options.time, options.bytes};
    Fetcher fetch(stream, budget);
    int64_t available = meta.rows;
    if (available <= 0)
        for (const auto& g : meta.groups) available += g.rows;
    const size_t want = static_cast<size_t>(std::min<int64_t>(static_cast<int64_t>(options.rows), available));
    for (size_t f = 0; f < meta.fields.size(); ++f) {
        auto& column = rows.fields[f];
        const auto& element = meta.schema[meta.fields[f]];
        if (element.nested) {
            column.state = State::nested;
            continue;
        }
        if (f >= options.fields || want == 0 || budget.expired() || budget.exhausted) {
            rows.partial = rows.partial || (f < options.fields && want > 0);
            continue;
        }
        const Column col{element.type, element.length, element.repetition == Repetition::optional};
        column.state = State::ok;
        for (const auto& group : meta.groups) {
            if (column.values.size() >= want) break;
            if (group.rows == 0) continue;
            if (element.leaf < 0 || static_cast<size_t>(element.leaf) >= group.chunks.size()) {
                column.state = State::failed;
                break;
            }
            const auto& chunk = group.chunks[static_cast<size_t>(element.leaf)];
            const size_t need = std::min<size_t>({want - column.values.size(), static_cast<size_t>(group.rows),
                                                  static_cast<size_t>(std::max<int64_t>(chunk.values, 0))});
            if (need == 0) continue;
            const auto state = chunkValues(fetch, budget, chunk, col, need, column.values);
            if (state != State::ok) {
                column.state = state;
                break;
            }
        }
        // A column cut short by a damaged page still shows what it has.
        if (column.state == State::failed && !column.values.empty()) {
            column.state = State::ok;
            rows.partial = true;
        } else if (column.state != State::ok) rows.partial = rows.partial || column.state == State::failed;
    }
    bool first = true;
    for (const auto& column : rows.fields) {
        if (column.state != State::ok) continue;
        rows.count = first ? column.values.size() : std::min(rows.count, column.values.size());
        first = false;
    }
    return rows;
} catch (const std::bad_alloc&) {
    return {};
}
}
