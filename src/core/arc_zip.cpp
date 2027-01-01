#include "arc_formats.h"
#include "tools.h"

namespace eve::arc {
namespace {
// A split archive keeps its central directory on the last disk and the entries live in parts that are not there.
bool splitArchive(const IByteStream& stream) noexcept try {
    const uint64_t total = stream.size();
    if (total < 22) return false;
    const auto window = static_cast<size_t>(std::min<uint64_t>(total, 22 + 65535));
    const auto tail = stream.read(total - window, window);
    if (!tail) return false;
    const auto at = chars(*tail).rfind("PK\x05\x06"sv);
    return at != std::string_view::npos && (View(*tail).le16(at + 4) != 0 || View(*tail).le16(at + 6) != 0);
} catch (...) {
    return false;
}
}

bool looksLikeZip(Bytes prefix) noexcept {
    const auto s = chars(prefix);
    return s.starts_with("PK\x03\x04"sv) || s.starts_with("PK\x05\x06"sv) || s.starts_with("PK\x07\x08"sv);
}

Result<void> listZip(archive::Listing& listing, std::shared_ptr<IByteStream> stream, Language, const Limits& limits) try {
    auto zip = ZipArchive::open(stream, limits.entries);
    if (!zip) {
        if (stream && splitArchive(*stream)) return fail("Multi-part ZIP archives are not supported");
        return std::unexpected(zip.error());
    }
    listing.format = L"ZIP";
    // Names without the UTF-8 flag are in the OEM code page, as Explorer reads them.
    const UINT legacy = GetOEMCP();
    for (const auto& entry : zip->entries())
        if (!archive::add(listing, archive::decodeName(entry.name, legacy), entry.directory, entry.size, entry.encrypted))
            return fail("Archive is too complex");
    return {};
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported ZIP archive", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
}
}
