#pragma once
#include "binfo_io.h"

// The PE inspector: the parsed headers of one image, and the blocks each part of the file turns into. An RVA is mapped
// through the section table only; the file is never loaded, and every value read from it is checked before it is used.
namespace eve::binfo::detail {
// What is parsed at most, whatever the file claims.
inline constexpr size_t maxSections = 96, maxDescriptors = 2000, maxThunks = 65536, maxExports = 65536;
// What is listed at most; the rest is counted in Table::omitted.
inline constexpr size_t listedLibraries = 200, listedPerLibrary = 1000, listedFunctions = 20000, listedExports = 20000;

// Indexes of the data directories.
enum : size_t {
    dirExport, dirImport, dirResource, dirException, dirSecurity, dirRelocation, dirDebug, dirArchitecture,
    dirGlobalPointer, dirTls, dirLoadConfig, dirBoundImport, dirImportAddress, dirDelayImport, dirClr
};

struct Section {
    std::wstring name;
    uint32_t virtualSize{}, virtualAddress{}, rawSize{}, rawOffset{}, flags{};
    uint64_t mapOffset{};   // where the loader starts reading the data: the raw pointer rounded down to a sector
};
// `address` is an RVA, except for the certificate table, where it is a file offset.
struct Directory {
    uint32_t address{}, size{};
};
// Where an RVA lies in the file and how many bytes of the file follow it there.
struct Place {
    uint64_t offset, available;
};

struct Pe {
    uint64_t fileSize{}, headerOffset{};
    bool pe64{}, damaged{};   // damaged: the headers end before what they describe does
    uint16_t machine{}, characteristics{}, subsystem{}, dllCharacteristics{};
    uint32_t timestamp{}, symbolTable{}, symbolCount{}, entry{}, imageSize{}, headersSize{}, checksum{};
    uint32_t sectionAlignment{}, fileAlignment{}, claimedSections{};
    uint64_t imageBase{};
    uint8_t linkerMajor{}, linkerMinor{};
    std::array<uint16_t, 2> osVersion{}, imageVersion{}, subsystemVersion{};
    std::array<Directory, 16> directory{};
    std::vector<Section> sections;

    [[nodiscard]] std::optional<Place> place(uint64_t rva) const noexcept;
    [[nodiscard]] bool isDll() const noexcept { return characteristics & 0x2000; }
    [[nodiscard]] const Directory& dir(size_t index) const noexcept { return directory[index]; }
};

// Parses the DOS, COFF and optional headers and the section table: nullopt when no "PE\0\0" is where the DOS header points.
[[nodiscard]] std::optional<Pe> readPe(Reader& reader);
// The whole report of a PE file; nullopt when `stream` holds none. `budget` is the milliseconds it may wait on the stream.
[[nodiscard]] std::optional<Report> inspectPe(const IByteStream& stream, uint64_t size, Bytes head, const Language& language, ULONGLONG budget = timeBudget);

// The readable form of a decorated C++ name ("?Foo@Bar@@QEAAHH@Z" becomes "Bar::Foo(int)"), from dbghelp's
// UnDecorateSymbolName: the DLL is loaded from System32 on first use, every call goes through one process-wide lock,
// and one report makes a bounded number of calls in a bounded time. Anything else than a readable name is empty.
class Undecorator {
public:
    [[nodiscard]] std::wstring operator()(std::string_view decorated);
private:
    size_t calls_{};
    ULONGLONG started_{};
};

// What the blocks share while one report is built.
struct Context {
    Reader& reader;
    const Pe& pe;
    const Words& words;
    bool partial{};   // a limit cut something short or a structure was damaged

    // What one block learns that another one shows.
    bool reproducible{}, shadowStack{}, stackCookie{}, safeSeh{}, driverImports{}, armEc{}, armX{};
    bool managed{}, managedOnly{}, required32{}, preferred32{};
    bool hasManifest{};
    std::wstring executionLevel, installer;
    std::vector<Field> versionFields, resourceFields;
    Undecorator names;

    // Up to `length` bytes at an RVA, never past the raw data of the section that holds it.
    [[nodiscard]] Blob at(uint64_t rva, uint64_t length);
    // The NUL-terminated bytes at an RVA, at most `limit` of them.
    [[nodiscard]] std::string text(uint64_t rva, size_t limit = textLimit);
};

// imports and exports (binfo_pe_imports.cpp)
[[nodiscard]] std::optional<Block> exportsBlock(Context& ctx);
void importBlocks(Context& ctx, std::vector<Block>& out);
// resources (binfo_pe_res.cpp): version strings, counts by type, the manifest's execution level
void readResources(Context& ctx);
// debug directory, load configuration, CLR header, overlay (binfo_pe_misc.cpp)
[[nodiscard]] std::optional<Block> debugBlock(Context& ctx);
void readLoadConfig(Context& ctx);
[[nodiscard]] std::optional<Block> clrBlock(Context& ctx);
[[nodiscard]] std::optional<Block> overlayBlock(Context& ctx);
// certificate table (binfo_sign.cpp)
[[nodiscard]] Block signatureBlock(Context& ctx);
}
