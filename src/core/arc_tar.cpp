#include "arc_formats.h"
#include "tar.h"

namespace eve::arc {
bool looksLikeTar(Bytes prefix) noexcept {
    if (prefix.size() < 512) return false;
    return archive::TarReader::looksLikeHeader(prefix.first(512)) || chars(prefix).substr(257, 5) == "ustar"sv;
}

Result<void> listTarFile(archive::Listing& listing, const IByteStream& stream, Language language,
                         const Limits& limits) try {
    Source src(stream, limits);
    archive::TarReader reader(listing, limits.entries);
    const uint64_t total = src.size();
    uint64_t position = 0;
    while (!reader.finished() && position < total && !src.spent()) {
        if (const auto jump = reader.skippable()) {
            const auto n = std::min<uint64_t>(jump, total - position);
            reader.skip(n);
            position += n;
            continue;
        }
        const auto n = static_cast<size_t>(std::min<uint64_t>(reader.wanted(), total - position));
        auto chunk = src.read(position, n);
        if (!chunk) {
            if (src.spent()) break;
            return std::unexpected(chunk.error());
        }
        position += chunk->size();
        (void)reader.feed(*chunk);
    }
    if (reader.entries() == 0 && reader.damaged()) return fail("Invalid or unsupported tar archive");
    listing.format = L"TAR";
    if (reader.damaged()) notePartial(listing, language, Partial::damaged);
    else if (src.spent()) notePartial(listing, language, Partial::scanLimit);
    else if (listing.nodes >= archive::maxNodes || (reader.finished() && reader.entries() >= limits.entries))
        notePartial(listing, language, Partial::tooMany);
    else if (!reader.finished() && (reader.skippable() > 0 || reader.wanted() != 512))
        notePartial(listing, language, Partial::damaged);   // the file ends inside an entry
    return {};
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported tar archive", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
}
}
