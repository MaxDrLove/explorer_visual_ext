#include "data_clip.h"

#if ENABLE_EXTRA_CODECS
#include "data_sqlite.h"
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <optional>

namespace eve::data::clip {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using sqlite::Value;

constexpr uint64_t headerSize = 24, chunkHeader = 16;
constexpr size_t maxChunks = 20000, previewLimit = 8 * MiB, glanceBytes = 256;
constexpr auto walkTime = 250ms, readTime = 700ms;
constexpr double maxCanvasSide = 1'000'000;

uint64_t be64(Bytes b, size_t i) noexcept {
    uint64_t v = 0;
    for (size_t k = 0; k < 8; ++k) v = v << 8 | (i + k < b.size() ? octet(b, i + k) : 0u);
    return v;
}

bool sameText(std::wstring_view a, std::wstring_view b) noexcept {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

// A window of the file presented as a stream of its own, so the SQLite reader never copies the whole database.
class Slice final : public IByteStream {
    const IByteStream& in_;
    uint64_t start_, size_;
public:
    Slice(const IByteStream& in, uint64_t start, uint64_t size) : in_(in), start_(start), size_(size) {}
    uint64_t size() const override { return size_; }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        if (offset > size_ || length > size_ - offset) return fail("Read past the end of the embedded database", E_INVALIDARG);
        return in_.read(start_ + offset, length);
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};

struct Tag {
    std::array<char, 8> name{};
    uint64_t length{};
    [[nodiscard]] std::string_view view() const noexcept { return {name.data(), name.size()}; }
    [[nodiscard]] bool chunk() const noexcept { return view().substr(0, 4) == "CHNK"; }
};
std::optional<Tag> tagAt(const IByteStream& in, uint64_t at) {
    if (at > in.size() || in.size() - at < chunkHeader) return std::nullopt;
    const auto raw = in.read(at, chunkHeader);
    if (!raw || raw->size() < chunkHeader) return std::nullopt;
    Tag t;
    std::memcpy(t.name.data(), raw->data(), t.name.size());
    t.length = be64(*raw, 8);
    return t;
}

struct Located {
    uint64_t offset{}, length{};    // payload of the CHNKSQLi chunk
    size_t seen{};                  // chunk headers read; 0 means the first chunk is not one
    bool found{};
};

// CHNKHead records where CHNKSQLi starts; when that pointer does not check out the chunk headers are walked (the
// raster blocks are skipped by their length), at most `maxChunks` of them and for at most `walkTime`.
Located locate(const IByteStream& in, uint64_t first) {
    Located out;
    const auto head = tagAt(in, first);
    if (!head || !head->chunk()) return out;
    out.seen = 1;
    const auto take = [&](uint64_t at, const Tag& tag) {
        out.offset = at + chunkHeader;
        out.length = tag.length;
        out.found = true;
    };
    if (head->view() == "CHNKHead" && head->length >= 16 && in.size() - first - chunkHeader >= 16) {
        if (const auto raw = in.read(first + chunkHeader + 8, 8); raw && raw->size() == 8) {
            const uint64_t at = be64(*raw, 0);
            if (const auto tag = at > first ? tagAt(in, at) : std::nullopt; tag && tag->view() == "CHNKSQLi") {
                take(at, *tag);
                return out;
            }
        }
    }
    const auto deadline = Clock::now() + walkTime;
    out.seen = 0;
    for (uint64_t pos = first; out.seen < maxChunks && Clock::now() < deadline;) {
        const auto tag = tagAt(in, pos);
        if (!tag || !tag->chunk()) break;
        ++out.seen;
        if (tag->view() == "CHNKSQLi") {
            take(pos, *tag);
            break;
        }
        if (tag->view() == "CHNKFoot" || tag->length > in.size() - pos - chunkHeader) break;
        pos += chunkHeader + tag->length;
    }
    return out;
}

sqlite::Object* table(sqlite::Database& db, std::wstring_view name) {
    for (auto& o : db.objects)
        if (o.kind == sqlite::Object::Kind::table && o.rootPage && sameText(o.name, name)) return &o;
    return nullptr;
}
size_t column(const sqlite::Object& t, std::wstring_view name) {
    for (size_t i = 0; i < t.columns.size(); ++i)
        if (sameText(t.columns[i].name, name)) return i;
    return SIZE_MAX;
}
// SQLite keeps whole REAL values as integers, so both storage classes count as a number.
std::optional<double> numeric(const sqlite::Row& row, size_t i) {
    if (i >= row.cells.size()) return std::nullopt;
    const auto& v = row.cells[i];
    if (v.kind == Value::Kind::integer) return static_cast<double>(v.integer);
    if (v.kind == Value::Kind::real && std::isfinite(v.real)) return v.real;
    return std::nullopt;
}
uint32_t dimension(std::optional<double> v) noexcept {
    return v && *v >= 1 && *v <= maxCanvasSide ? static_cast<uint32_t>(std::llround(*v)) : 0;
}

// Pixels per canvas unit at `dpi`; 0 when the unit is unknown.
double pixelsPer(int64_t unit, double dpi) noexcept {
    switch (unit) {
    case 0: return 1;
    case 1: return dpi / 2.54;
    case 2: return dpi / 25.4;
    case 3: return dpi;
    case 5: return dpi / 72;
    default: return 0;
    }
}

void readCanvas(sqlite::Reader& reader, sqlite::Object& t, Info& info) {
    const size_t unit = column(t, L"CanvasUnit"), width = column(t, L"CanvasWidth"), height = column(t, L"CanvasHeight"),
                 dpi = column(t, L"CanvasResolution"), depth = column(t, L"CanvasChannelBytes");
    const sqlite::Decode spec{.textChars = 8, .maxColumns = 256, .payloadLimit = 16 * 1024, .headBytes = 0};
    reader.rows(t, spec, [&](const sqlite::Row& row) {
        const auto w = numeric(row, width), h = numeric(row, height);
        if (!w || !h || *w <= 0 || *h <= 0) return true;
        info.canvas = true;
        info.width = *w;
        info.height = *h;
        if (const auto u = numeric(row, unit); u && *u >= 0 && *u < 64) info.unit = static_cast<int64_t>(*u);
        if (const auto d = numeric(row, dpi); d && *d > 0 && *d <= 100000) info.resolution = *d;
        if (const auto c = numeric(row, depth); c && (*c == 1 || *c == 2 || *c == 4)) info.channelBits = static_cast<uint32_t>(*c) * 8;
        const double scale = pixelsPer(info.unit, info.resolution);
        info.pixelWidth = dimension(scale > 0 ? std::optional(info.width * scale) : std::nullopt);
        info.pixelHeight = dimension(scale > 0 ? std::optional(info.height * scale) : std::nullopt);
        if (!info.pixelWidth || !info.pixelHeight) info.pixelWidth = info.pixelHeight = 0;
        return false;
    });
}

void readProject(sqlite::Reader& reader, sqlite::Object& t, Info& info) {
    const size_t version = column(t, L"ProjectInternalVersion");
    const sqlite::Decode spec{.textChars = 24, .maxColumns = 64, .payloadLimit = 16 * 1024, .headBytes = 0};
    reader.rows(t, spec, [&](const sqlite::Row& row) {
        if (version < row.cells.size() && row.cells[version].kind == Value::Kind::text) info.version = row.cells[version].text;
        return false;
    });
}

// The picture is kept only when the whole blob was read; a glance reads just the dimensions in front of it.
void readPreview(sqlite::Reader& reader, sqlite::Object& t, Info& info, bool picture) {
    const size_t image = column(t, L"ImageData"), width = column(t, L"ImageWidth"), height = column(t, L"ImageHeight");
    sqlite::Decode spec{.textChars = 8, .maxColumns = 256, .payloadLimit = glanceBytes, .headBytes = 0};
    if (picture && image != SIZE_MAX) {
        spec.payloadLimit = previewLimit + 4096;
        spec.keepColumn = image;
        spec.keepLimit = previewLimit;
    }
    reader.rows(t, spec, [&](const sqlite::Row& row) {
        if (!info.previewWidth) {
            info.previewWidth = dimension(numeric(row, width));
            info.previewHeight = dimension(numeric(row, height));
        }
        if (!picture || image >= row.cells.size()) return false;
        const auto& blob = row.cells[image];
        if (blob.kind != Value::Kind::blob || blob.cut || blob.bytes.size() != blob.size || blob.size < 8) return true;
        info.preview = blob.bytes;
        return false;
    });
}
}

bool probe(Bytes prefix) noexcept {
    return prefix.size() >= headerSize && chars(prefix).substr(0, magic.size()) == magic && be64(prefix, 16) >= headerSize;
}

Result<Info> read(const IByteStream& stream, bool picture) try {
    const uint64_t size = stream.size();
    if (size < headerSize) return fail("Invalid or truncated Clip Studio file");
    const auto head = stream.read(0, headerSize);
    if (!head || !probe(*head)) return fail("Invalid or truncated Clip Studio file");
    Info info;
    info.fileSize = size;
    info.declaredSize = be64(*head, 8);
    const auto where = locate(stream, be64(*head, 16));
    if (!where.seen) return fail("Invalid or truncated Clip Studio file");
    info.chunks = where.seen;
    if (!where.found) return info;

    const uint64_t available = size - where.offset;
    info.databaseOffset = where.offset;
    info.databaseSize = std::min(where.length, available);
    info.truncated = where.length > available;
    if (!info.databaseSize) return info;

    const Slice slice(stream, info.databaseOffset, info.databaseSize);
    sqlite::Options options;
    options.time = readTime;
    sqlite::Reader reader(slice, options);
    const auto header = reader.open();
    if (!header) {
        info.damaged = true;
        return info;
    }
    sqlite::Database db;
    reader.schema(db);
    if (auto* t = table(db, L"Canvas")) readCanvas(reader, *t, info);
    if (auto* t = table(db, L"Project")) readProject(reader, *t, info);
    if (auto* t = table(db, L"Layer")) {
        reader.count(*t);
        if (t->counted) {
            info.layersKnown = true;
            info.layersExact = t->exact;
            info.layers = t->rows ? t->rows - 1 : 0;    // the hidden root folder is not a layer
        }
    }
    if (auto* t = table(db, L"CanvasPreview")) readPreview(reader, *t, info, picture);
    info.damaged = reader.damaged() || header->truncated;
    return info;
} catch (const std::bad_alloc&) {
    return fail("Clip Studio file is too complex", E_OUTOFMEMORY);
} catch (const wil::ResultException& e) {
    return fail("Invalid or truncated Clip Studio file", e.GetErrorCode());
}
}
#endif
