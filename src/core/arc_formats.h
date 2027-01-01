#pragma once
#include "arc_io.h"

// Listing readers behind the ArchiveListHandler. Each one fills a Listing (format, note, entries) from a seekable stream
// without extracting anything. A damaged or oversized archive yields a partial listing plus a note; only input that is
// not the format at all (or an I/O error before anything was read) fails. `looksLike*` check the leading magic of the
// 64 KiB prefix the registry hands to probe().
namespace eve::arc {
[[nodiscard]] bool looksLikeZip(Bytes prefix) noexcept;
[[nodiscard]] bool looksLikeTar(Bytes prefix) noexcept;
[[nodiscard]] bool looksLikeGzip(Bytes prefix) noexcept;
[[nodiscard]] bool looksLikeCab(Bytes prefix) noexcept;
[[nodiscard]] bool looksLikeDisc(Bytes prefix) noexcept;   // ISO 9660 / UDF volume recognition area
[[nodiscard]] bool looksLikeLzh(Bytes prefix) noexcept;

[[nodiscard]] Result<void> listZip(archive::Listing& listing, std::shared_ptr<IByteStream> stream, Language language,
                                   const Limits& limits = {});
[[nodiscard]] Result<void> listTarFile(archive::Listing& listing, const IByteStream& stream, Language language,
                                       const Limits& limits = {});
// Plain single-file gzip, or a tar inside gzip (detected from the first decompressed block); multi-member aware.
[[nodiscard]] Result<void> listGzip(archive::Listing& listing, const IByteStream& stream, Language language,
                                    const Limits& limits = {});
[[nodiscard]] Result<void> listCab(archive::Listing& listing, const IByteStream& stream, Language language,
                                   const Limits& limits = {});
// UDF when present (ISO/UDF bridge discs keep the real tree there), else Joliet, else plain ISO 9660 with Rock Ridge names.
[[nodiscard]] Result<void> listDisc(archive::Listing& listing, const IByteStream& stream, Language language,
                                    const Limits& limits = {});
[[nodiscard]] Result<void> listLzh(archive::Listing& listing, const IByteStream& stream, Language language,
                                   const Limits& limits = {});
// CRC-16/ARC as used by LZH headers (exposed for the tests).
[[nodiscard]] uint16_t lzhCrc16(Bytes data, uint16_t crc = 0) noexcept;
}
