#pragma once
#include "core.h"
#include <chrono>
#include <string_view>

// Reader of the ITSF container of compressed HTML Help (.chm) files: the directory of named objects, the stored
// section 0 and the LZX-compressed section 1, which is decoded by reset interval so that reading one object never
// needs the whole section. Files are only parsed, never executed or opened through the system (no ms-its: links,
// no hh.exe, no itss.dll). Every offset, length and count comes from the file and is checked against its size and
// hard limits, so a hostile or cut file yields a partial result instead of a hang or a huge allocation.
namespace eve::chm {
using Clock = std::chrono::steady_clock;

inline constexpr size_t kMaxEntries = 200'000;   // directory entries kept
inline constexpr size_t kMaxFrames = 768;        // 32 KiB frames one File decodes in total (24 MiB)

struct Entry {
    std::string name;   // UTF-8 as stored: "/index.htm", "/#SYSTEM", "::DataSpace/..."; directories end with '/'
    uint64_t offset{}, length{};
    uint32_t section{};   // 0: stored as is, 1: LZX compressed, anything else is unsupported
};

struct Content {
    Buffer data;
    bool complete{};   // false: damage or a limit stopped the read short of what was asked for
};

// What the control data of the compressed section declares.
struct Packing {
    bool present{};   // the file has a compressed section
    bool usable{};    // ... that this reader can decode
    unsigned windowBits{};
    uint64_t resetFrames{};        // the LZX state restarts every so many 32 KiB frames; 0: never
    uint64_t length{}, packed{};   // size of the section decoded / as stored
};

// True when `prefix` starts like an ITSF file. Only the first bytes are looked at.
[[nodiscard]] bool looksLikeChm(Bytes prefix) noexcept;
// ASCII case-insensitive comparison: names inside a CHM do not depend on case.
[[nodiscard]] bool iequals(std::string_view a, std::string_view b) noexcept;

class File {
public:
    // Fails when `stream` is not an ITSF file or its directory cannot be used at all. Reads made through the File
    // stop at `deadline` (partial results).
    [[nodiscard]] static Result<File> open(const IByteStream& stream, Clock::time_point deadline);

    [[nodiscard]] uint32_t version() const noexcept { return version_; }
    [[nodiscard]] uint32_t language() const noexcept { return language_; }   // LCID of the header
    [[nodiscard]] const std::vector<Entry>& entries() const noexcept { return entries_; }
    // The directory was cut short, inconsistent or larger than the limits: entries may be missing.
    [[nodiscard]] bool damaged() const noexcept { return damaged_; }
    [[nodiscard]] const Entry* find(std::string_view name) const noexcept;
    [[nodiscard]] const Packing& packing();
    // Up to `limit` bytes of an object. Fails only when nothing at all could be read.
    [[nodiscard]] Result<Content> read(const Entry& entry, size_t limit);
    [[nodiscard]] Clock::time_point deadline() const noexcept { return deadline_; }

private:
    File(const IByteStream& stream, Clock::time_point deadline) noexcept : stream_(&stream), deadline_(deadline) {}
    [[nodiscard]] Result<void> load();
    void parseChunk(Bytes chunk);
    void loadPacking();
    [[nodiscard]] Result<Content> readStored(const Entry& entry, size_t limit);
    [[nodiscard]] Result<Content> readPacked(const Entry& entry, size_t limit);

    const IByteStream* stream_;
    Clock::time_point deadline_;
    uint64_t size_{}, contentStart_{}, packedStart_{};
    uint32_t version_{}, language_{};
    bool damaged_{}, packingLoaded_{};
    size_t decoded_{};   // frames decoded so far
    std::vector<Entry> entries_;
    Packing packing_;
    std::vector<uint64_t> table_;   // compressed offset of every 32 KiB frame
};
}
