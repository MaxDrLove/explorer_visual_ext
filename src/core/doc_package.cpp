#include "doc_common.h"

namespace eve::doc {
namespace {
std::string normalised(std::string_view name) {
    std::string out(name);
    std::ranges::replace(out, '\\', '/');
    size_t skip = 0;
    while (skip < out.size() && (out[skip] == '/' || (out.compare(skip, 2, "./") == 0))) skip += out[skip] == '/' ? 1 : 2;
    return out.substr(skip);
}
}

bool zipSignature(Bytes prefix) noexcept {
    return chars(prefix).starts_with("PK\x03\x04"sv);
}

std::optional<FirstEntry> firstEntry(Bytes b) try {
    if (!zipSignature(b) || b.size() < 30) return std::nullopt;
    const auto flags = number(b, 6, 2, true), method = number(b, 8, 2, true);
    const size_t packed = number(b, 18, 4, true), nameLength = number(b, 26, 2, true), extraLength = number(b, 28, 2, true);
    if (30 + nameLength > b.size()) return std::nullopt;
    FirstEntry entry{std::string(chars(b).substr(30, nameLength)), std::nullopt};
    const size_t start = 30 + nameLength + extraLength;
    if (start > b.size()) return entry;
    const auto rest = b.subspan(start);
    if (!(flags & 8)) {
        if (packed <= 4096 && packed <= rest.size()) {
            if (method == 0) {
                entry.text = std::string(chars(rest.first(packed)));
            } else if (method == 8) {
                if (auto inflated = inflateRaw(rest.first(packed), 4096)) entry.text = std::string(chars(*inflated));
            }
        }
    } else if (method == 0) {
        // With a data descriptor (bit 3) the header holds no sizes: stored data ends where the descriptor starts.
        const auto tail = chars(rest.first(std::min<size_t>(rest.size(), 4096 + 4)));
        if (const auto end = tail.find("PK\x07\x08"sv); end != tail.npos) entry.text = std::string(tail.substr(0, end));
    } else if (method == 8) {
        if (auto inflated = inflateRaw(rest.first(std::min<size_t>(rest.size(), 4096)), 4096)) entry.text = std::string(chars(*inflated));
    }
    return entry;
} catch (...) {
    return std::nullopt;
}

Result<Package> Package::open(std::shared_ptr<IByteStream> stream) try {
    auto zip = ZipArchive::open(std::move(stream), 100000);
    if (!zip) return std::unexpected(zip.error());
    Package package(std::move(*zip));
    for (const auto& entry : package.zip_.entries()) {
        if (entry.directory) continue;
        auto name = normalised(entry.name);
        package.folded_.try_emplace(lower(name), &entry);
        package.exact_.try_emplace(std::move(name), &entry);
    }
    return package;
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported ZIP archive", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
}

const ZipArchive::Entry* Package::find(std::string_view path) const {
    const auto name = normalised(path);
    if (const auto it = exact_.find(name); it != exact_.end()) return it->second;
    if (const auto it = folded_.find(lower(name)); it != folded_.end()) return it->second;
    return nullptr;
}
Result<Buffer> Package::extract(const ZipArchive::Entry& entry, size_t limit) const {
    return zip_.extract(entry, limit);
}
Result<Buffer> Package::read(std::string_view path, size_t limit) const {
    const auto* entry = find(path);
    if (!entry) return fail("Missing archive entry");
    return extract(*entry, limit);
}
Result<wil::com_ptr<IWICBitmapSource>> Package::picture(std::string_view path) const {
    auto bytes = read(path, maxEncodedImage);
    if (!bytes) return std::unexpected(bytes.error());
    return decodeImage(*bytes);
}
size_t Package::filesUnder(std::string_view folder) const {
    const auto prefix = lower(normalised(folder));
    size_t count = 0;
    for (const auto& [name, entry] : folded_)
        if (name.starts_with(prefix) && name.size() > prefix.size()) ++count;
    return count;
}

const ZipArchive::Entry* resolveHref(const Package& package, std::string_view baseFile, std::string_view href,
                                     std::string* resolved) {
    for (const bool decode : {true, false}) {
        const auto path = joinPath(baseFile, href, decode);
        if (!path) continue;
        if (const auto* entry = package.find(*path)) {
            if (resolved) *resolved = *path;
            return entry;
        }
    }
    return nullptr;
}

std::optional<Node> readXml(const Package& package, std::string_view path, size_t limit) try {
    const auto* entry = package.find(path);
    if (!entry) return std::nullopt;
    auto bytes = package.extract(*entry, limit);
    if (!bytes) return std::nullopt;
    return parseXml(utf8Text(*bytes));
} catch (const std::bad_alloc&) {
    return std::nullopt;
}

wil::com_ptr<IWICBitmapSource> firstPicture(const Package& package, std::span<const std::string> paths, size_t attempts) {
    for (const auto& path : paths) {
        if (!attempts) break;
        if (!package.find(path)) continue;
        --attempts;
        if (auto picture = package.picture(path)) return *picture;
    }
    return nullptr;
}
}
