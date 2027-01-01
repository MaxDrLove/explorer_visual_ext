#include "dump.h"
#include <cstring>

namespace eve::dump {
namespace {
using namespace std::literals;

enum class Id : size_t {
    png, jpeg, gif, bmp, webp, tiff, icon, cursor, psd, heic, avif,
    pdf, zip, docx, xlsx, pptx, odf, epub, jar,
    sevenZip, rar, gzip, bzip2, xz, zstd, lz4, zlib, cab, iso, tar,
    sqlite, exe, dll, dos, elf, elfObject, elfCore, macho, javaClass, wasm,
    wav, avi, mp3, mp4, mp4Audio, quicktime, ogg, flac, matroska, webm, asf, midi,
    ole, leveldb, plist, pcap, gitPack, hdf5, numpy, parquet,
    lnk, registry, minidump, truetype, opentype, eot, woff, woff2,
    count
};
// One row per Id, in the same order. Names that other handlers already use (PNG image, ZIP archive, Parquet file...)
// share their translations.
constexpr Kind table[]{
    {L"PNG image", ".png", true},
    {L"JPEG image", ".jpg", true},
    {L"GIF image", ".gif", true},
    {L"BMP image", ".bmp", true},
    {L"WebP image", ".webp", true},
    {L"TIFF image", ".tif", true},
    {L"Windows icon", ".ico", true},
    {L"Windows cursor", ".cur", true},
    {L"Photoshop document", ".psd", false},
    {L"HEIC image", ".heic", true},
    {L"AVIF image", ".avif", true},
    {L"PDF document", ".pdf", false},
    {L"ZIP archive", ".zip", false},
    {L"Word document", ".docx", false},
    {L"Excel workbook", ".xlsx", false},
    {L"PowerPoint presentation", ".pptx", false},
    {L"OpenDocument file", "", false},
    {L"EPUB book", ".epub", false},
    {L"Java archive", ".jar", false},
    {L"7-Zip archive", ".7z", false},
    {L"RAR archive", ".rar", false},
    {L"gzip data", ".gz", false},
    {L"bzip2 data", ".bz2", false},
    {L"XZ data", ".xz", false},
    {L"Zstandard data", ".zst", false},
    {L"LZ4 data", ".lz4", false},
    {L"zlib data", "", false},
    {L"Cabinet archive", ".cab", false},
    {L"ISO disc image", ".iso", false},
    {L"tar archive", ".tar", false},
    {L"SQLite database", ".sqlite", false},
    {L"Windows executable", ".exe", false},
    {L"Windows DLL", ".dll", false},
    {L"DOS executable", "", false},
    {L"ELF executable", "", false},
    {L"ELF object file", ".o", false},
    {L"ELF core dump", "", false},
    {L"Mach-O binary", "", false},
    {L"Java class file", ".class", false},
    {L"WebAssembly module", ".wasm", false},
    {L"WAV audio", ".wav", false},
    {L"AVI video", ".avi", false},
    {L"MP3 audio", ".mp3", false},
    {L"MP4 video", ".mp4", false},
    {L"MP4 audio", ".m4a", false},
    {L"QuickTime movie", ".mov", false},
    {L"Ogg media", ".ogg", false},
    {L"FLAC audio", ".flac", false},
    {L"Matroska video", ".mkv", false},
    {L"WebM video", ".webm", false},
    {L"Windows Media file", ".wmv", false},
    {L"MIDI file", ".mid", false},
    {L"OLE compound file", "", false},
    {L"LevelDB table", ".ldb", false},
    {L"Apple property list", ".plist", false},
    {L"Packet capture", ".pcap", false},
    {L"Git pack file", ".pack", false},
    {L"HDF5 file", ".h5", false},
    {L"NumPy array", ".npy", false},
    {L"Parquet file", ".parquet", false},
    {L"Windows shortcut", ".lnk", false},
    {L"Windows registry hive", "", false},
    {L"Windows minidump", ".dmp", false},
    {L"TrueType font", ".ttf", false},
    {L"OpenType font", ".otf", false},
    {L"Embedded OpenType font", ".eot", false},
    {L"WOFF font", ".woff", false},
    {L"WOFF2 font", ".woff2", false},
};
static_assert(std::size(table) == static_cast<size_t>(Id::count), "one Kind per Id");

const Kind* kindOf(Id id) noexcept { return &table[static_cast<size_t>(id)]; }

unsigned u8(std::string_view s, size_t at) noexcept { return at < s.size() ? static_cast<unsigned char>(s[at]) : 0u; }
uint32_t integer(std::string_view s, size_t at, unsigned count, bool little) noexcept {
    uint32_t value = 0;
    for (unsigned i = 0; i < count; ++i)
        value |= static_cast<uint32_t>(u8(s, at + i)) << (8 * (little ? i : count - 1 - i));
    return value;
}
uint32_t le16(std::string_view s, size_t at) noexcept { return integer(s, at, 2, true); }
uint32_t le32(std::string_view s, size_t at) noexcept { return integer(s, at, 4, true); }
uint32_t be16(std::string_view s, size_t at) noexcept { return integer(s, at, 2, false); }
uint32_t be32(std::string_view s, size_t at) noexcept { return integer(s, at, 4, false); }
bool has(std::string_view s, size_t at, std::string_view magic) noexcept {
    return at <= s.size() && s.size() - at >= magic.size() && s.compare(at, magic.size(), magic) == 0;
}

bool bitmapHeader(std::string_view s, uint64_t size) noexcept {
    if (!has(s, 0, "BM"sv) || s.size() < 30 || le32(s, 6) != 0) return false;
    const auto header = le32(s, 14), pixels = le32(s, 10);
    const bool known = header == 12 || header == 40 || header == 52 || header == 56 || header == 64 ||
                       header == 108 || header == 124;
    return known && pixels >= 14 + header && pixels < size;
}
// ICO and CUR: a directory of images, the first of which must lie inside the file.
bool iconDirectory(std::string_view s, uint64_t size, unsigned type) noexcept {
    if (s.size() < 22 || le16(s, 0) != 0 || le16(s, 2) != type) return false;
    const auto count = le16(s, 4);
    const auto bytes = le32(s, 14), offset = le32(s, 18);
    return count >= 1 && count <= 256 && u8(s, 9) == 0 && bytes > 0 && offset >= 6 + 16 * count &&
           uint64_t(offset) + bytes <= size;
}

// The first entry of a ZIP tells which kind of package it is.
const Kind* zipKind(std::string_view s) noexcept {
    if (s.size() <= 30 || !has(s, 0, "PK\x03\x04"sv)) return kindOf(Id::zip);
    const size_t nameLength = le16(s, 26), extraLength = le16(s, 28);
    const auto name = s.substr(30, std::min(nameLength, s.size() - 30));
    if (name == "mimetype"sv) {
        const auto body = s.substr(std::min(s.size(), 30 + nameLength + extraLength));
        if (body.starts_with("application/epub+zip"sv)) return kindOf(Id::epub);
        if (body.starts_with("application/vnd.oasis.opendocument"sv)) return kindOf(Id::odf);
    } else if (name == "[Content_Types].xml"sv) {
        if (s.contains("word/document.xml"sv)) return kindOf(Id::docx);
        if (s.contains("xl/workbook.xml"sv)) return kindOf(Id::xlsx);
        if (s.contains("ppt/presentation.xml"sv)) return kindOf(Id::pptx);
    } else if (name.starts_with("META-INF/"sv)) {
        return kindOf(Id::jar);
    }
    return kindOf(Id::zip);
}

// MZ: a PE image when the header the DOS stub points to says so, a plain DOS program otherwise.
const Kind* portable(std::string_view s) noexcept {
    if (s.size() < 0x40) return nullptr;
    const size_t next = le32(s, 0x3c);
    if (next >= 0x40 && has(s, next, "PE\0\0"sv)) return kindOf(le16(s, next + 22) & 0x2000 ? Id::dll : Id::exe);
    const auto relocations = le16(s, 0x18);
    return relocations >= 0x1c && relocations <= 0x200 ? kindOf(Id::dos) : nullptr;
}

const Kind* elfKind(std::string_view s) noexcept {
    if (s.size() < 20 || (u8(s, 4) != 1 && u8(s, 4) != 2) || (u8(s, 5) != 1 && u8(s, 5) != 2)) return nullptr;
    const auto type = integer(s, 16, 2, u8(s, 5) == 1);
    if (type == 1) return kindOf(Id::elfObject);
    return type == 4 ? kindOf(Id::elfCore) : kindOf(Id::elf);
}

// Java classes share CAFEBABE with universal Mach-O files; a class file's version (45 and up) is where a fat
// file keeps its small architecture count.
const Kind* cafeBabe(std::string_view s) noexcept {
    if (s.size() < 8) return nullptr;
    return be32(s, 4) >= 45 ? kindOf(Id::javaClass) : kindOf(Id::macho);
}

// Length of the MPEG audio frame that starts at `at`, 0 when no valid frame header is there.
size_t mpegFrame(std::string_view s, size_t at) noexcept {
    if (s.size() < at + 4 || u8(s, at) != 0xff || (u8(s, at + 1) & 0xe0) != 0xe0) return 0;
    const unsigned version = (u8(s, at + 1) >> 3) & 3, layer = (u8(s, at + 1) >> 1) & 3;   // 3 = MPEG-1 / layer I
    const unsigned rate = u8(s, at + 2) >> 4, frequency = (u8(s, at + 2) >> 2) & 3, padding = (u8(s, at + 2) >> 1) & 1;
    if (version == 1 || layer == 0 || rate == 0 || rate == 15 || frequency == 3) return 0;
    static constexpr unsigned mpeg1[3][15]{
        {0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448},
        {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384},
        {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320}};
    static constexpr unsigned mpeg2[2][15]{
        {0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256},
        {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}};
    static constexpr unsigned hertz[3]{44100, 48000, 32000};
    const bool first = version == 3;
    const unsigned kbps = first ? mpeg1[3 - layer][rate] : mpeg2[layer == 3 ? 0 : 1][rate];
    const unsigned samples = hertz[frequency] >> (first ? 0 : version == 2 ? 1 : 2);
    if (layer == 3) return (12000u * kbps / samples + padding) * 4;
    return (layer == 2 || first ? 144u : 72u) * 1000u * kbps / samples + padding;
}
bool audioStream(std::string_view s) noexcept {
    if (has(s, 0, "ID3"sv))
        return u8(s, 3) >= 2 && u8(s, 3) <= 4 && u8(s, 4) != 0xff && (u8(s, 5) & 0x0f) == 0 &&
               ((u8(s, 6) | u8(s, 7) | u8(s, 8) | u8(s, 9)) & 0x80) == 0;
    const auto frame = mpegFrame(s, 0);
    return frame && mpegFrame(s, frame) != 0;
}

const Kind* brandKind(std::string_view s) noexcept {
    const size_t box = be32(s, 0);
    if (box < 16 || box > 512 || box % 4 != 0) return nullptr;
    const auto brand = s.substr(8, 4);
    if (brand == "qt  "sv) return kindOf(Id::quicktime);
    if (brand == "M4A "sv || brand == "M4B "sv || brand == "M4P "sv) return kindOf(Id::mp4Audio);
    for (const auto heic : {"heic"sv, "heix"sv, "heim"sv, "heis"sv, "hevc"sv, "hevx"sv, "mif1"sv, "msf1"sv})
        if (brand == heic) return kindOf(Id::heic);
    if (brand == "avif"sv || brand == "avis"sv) return kindOf(Id::avif);
    return kindOf(Id::mp4);
}

// sfnt header: numTables and the three binary-search fields derived from it.
bool sfntHeader(std::string_view s) noexcept {
    const unsigned tables = be16(s, 4);
    if (tables < 1 || tables > 128) return false;
    unsigned power = 1, exponent = 0;
    while (power * 2 <= tables) { power *= 2; ++exponent; }
    return be16(s, 6) == power * 16 && be16(s, 8) == exponent && be16(s, 10) == tables * 16 - power * 16;
}

// The CMF/FLG pair of a zlib stream: deflate with the usual 32 KiB window and a valid check value.
bool zlibHeader(std::string_view s) noexcept {
    const unsigned flags = u8(s, 1);
    return u8(s, 0) == 0x78 && (flags == 0x01 || flags == 0x5e || flags == 0x9c || flags == 0xda);
}
}

std::span<const Kind> kinds() noexcept { return table; }

const Kind* sniff(Bytes head, uint64_t size, Bytes tail) noexcept {
    const auto s = chars(head);
    const auto end = tail.empty() && size <= head.size() ? s : chars(tail);   // a small file is its own tail
    if (s.size() < 4) return nullptr;
    // Images
    if (has(s, 0, "\x89PNG\r\n\x1a\n"sv)) return kindOf(Id::png);
    if (has(s, 0, "\xff\xd8\xff"sv)) return kindOf(Id::jpeg);
    if (has(s, 0, "GIF87a"sv) || has(s, 0, "GIF89a"sv)) return kindOf(Id::gif);
    if (bitmapHeader(s, size)) return kindOf(Id::bmp);
    if (has(s, 0, "RIFF"sv) && s.size() >= 12) {
        const auto form = s.substr(8, 4);
        if (form == "WEBP"sv) return kindOf(Id::webp);
        if (form == "WAVE"sv) return kindOf(Id::wav);
        if (form == "AVI "sv) return kindOf(Id::avi);
        return nullptr;
    }
    if (has(s, 0, "II\x2a\x00"sv) || has(s, 0, "MM\x00\x2a"sv) || has(s, 0, "II\x2b\x00"sv) || has(s, 0, "MM\x00\x2b"sv))
        return kindOf(Id::tiff);
    if (iconDirectory(s, size, 1)) return kindOf(Id::icon);
    if (iconDirectory(s, size, 2)) return kindOf(Id::cursor);
    if (has(s, 0, "8BPS"sv) && (be16(s, 4) == 1 || be16(s, 4) == 2)) return kindOf(Id::psd);
    if (has(s, 0, "\x89HDF\r\n\x1a\n"sv)) return kindOf(Id::hdf5);
    // Documents and packages
    if (has(s, 0, "%PDF-"sv)) return kindOf(Id::pdf);
    if (has(s, 0, "PK\x03\x04"sv)) return zipKind(s);
    if (has(s, 0, "PK\x05\x06"sv) || has(s, 0, "PK\x07\x08"sv)) return kindOf(Id::zip);
    if (has(s, 0, "7z\xbc\xaf\x27\x1c"sv)) return kindOf(Id::sevenZip);
    if (has(s, 0, "Rar!\x1a\x07\x00"sv) || has(s, 0, "Rar!\x1a\x07\x01\x00"sv)) return kindOf(Id::rar);
    if (has(s, 0, "\x1f\x8b\x08"sv)) return kindOf(Id::gzip);
    if (has(s, 0, "BZh"sv) && u8(s, 3) >= '1' && u8(s, 3) <= '9' &&
        (has(s, 4, "\x31\x41\x59\x26\x53\x59"sv) || has(s, 4, "\x17\x72\x45\x38\x50\x90"sv)))
        return kindOf(Id::bzip2);
    if (has(s, 0, "\xfd""7zXZ\x00"sv)) return kindOf(Id::xz);
    if (has(s, 0, "\x28\xb5\x2f\xfd"sv)) return kindOf(Id::zstd);
    if (has(s, 0, "\x04\x22\x4d\x18"sv)) return kindOf(Id::lz4);
    if (has(s, 0, "MSCF\0\0\0\0"sv)) return kindOf(Id::cab);
    if (has(s, 32769, "CD001"sv)) return kindOf(Id::iso);
    if (has(s, 257, "ustar"sv) && u8(s, 0) != 0) return kindOf(Id::tar);
    if (has(s, 0, "PACK\0\0\0"sv) && (u8(s, 7) == 2 || u8(s, 7) == 3)) return kindOf(Id::gitPack);
    if (has(s, 0, "SQLite format 3\0"sv)) return kindOf(Id::sqlite);
    if (has(s, 0, "\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1"sv)) return kindOf(Id::ole);
    if (has(s, 0, "bplist"sv) && u8(s, 6) >= '0' && u8(s, 6) <= '9' && u8(s, 7) >= '0' && u8(s, 7) <= '9')
        return kindOf(Id::plist);
    if (has(s, 0, "\x93NUMPY"sv)) return kindOf(Id::numpy);
    if (has(s, 0, "PAR1"sv) && (end.empty() || end.ends_with("PAR1"sv))) return kindOf(Id::parquet);
    if (end.size() >= 8 && size >= 48 && end.ends_with("\x57\xfb\x80\x8b\x24\x75\x47\xdb"sv)) return kindOf(Id::leveldb);
    // Programs and libraries
    if (has(s, 0, "MZ"sv)) return portable(s);
    if (has(s, 0, "\x7f""ELF"sv)) return elfKind(s);
    if (has(s, 0, "\xfe\xed\xfa\xce"sv) || has(s, 0, "\xfe\xed\xfa\xcf"sv) || has(s, 0, "\xce\xfa\xed\xfe"sv) ||
        has(s, 0, "\xcf\xfa\xed\xfe"sv))
        return kindOf(Id::macho);
    if (has(s, 0, "\xca\xfe\xba\xbe"sv)) return cafeBabe(s);
    if (has(s, 0, "\x00""asm\x01\x00\x00\x00"sv)) return kindOf(Id::wasm);
    // Media
    if (audioStream(s)) return kindOf(Id::mp3);
    if (has(s, 4, "ftyp"sv)) return brandKind(s);
    if (has(s, 4, "moov"sv) || has(s, 4, "mdat"sv) || has(s, 4, "wide"sv)) return kindOf(Id::quicktime);
    if (has(s, 0, "OggS\0"sv)) return kindOf(Id::ogg);
    if (has(s, 0, "fLaC"sv)) return kindOf(Id::flac);
    if (has(s, 0, "\x1a\x45\xdf\xa3"sv)) return s.substr(0, 64).contains("webm"sv) ? kindOf(Id::webm) : kindOf(Id::matroska);
    if (has(s, 0, "\x30\x26\xb2\x75\x8e\x66\xcf\x11"sv)) return kindOf(Id::asf);
    if (has(s, 0, "MThd\0\0\0\x06"sv)) return kindOf(Id::midi);
    if (has(s, 0, "\xd4\xc3\xb2\xa1"sv) || has(s, 0, "\xa1\xb2\xc3\xd4"sv) || has(s, 0, "\x4d\x3c\xb2\xa1"sv) ||
        has(s, 0, "\xa1\xb2\x3c\x4d"sv) ||
        (has(s, 0, "\x0a\x0d\x0d\x0a"sv) && (has(s, 8, "\x1a\x2b\x3c\x4d"sv) || has(s, 8, "\x4d\x3c\x2b\x1a"sv))))
        return kindOf(Id::pcap);
    // Windows data and fonts
    if (has(s, 0, "L\0\0\0\x01\x14\x02\0\0\0\0\0\xc0\0\0\0\0\0\0F"sv)) return kindOf(Id::lnk);
    if (has(s, 0, "regf"sv) && le32(s, 20) == 1) return kindOf(Id::registry);
    if (has(s, 0, "MDMP"sv) && le16(s, 4) == 0xa793) return kindOf(Id::minidump);
    if ((has(s, 0, "\x00\x01\x00\x00"sv) || has(s, 0, "true"sv)) && sfntHeader(s)) return kindOf(Id::truetype);
    if (has(s, 0, "OTTO"sv) && sfntHeader(s)) return kindOf(Id::opentype);
    if (has(s, 0, "ttcf"sv) && (be32(s, 4) == 0x00010000 || be32(s, 4) == 0x00020000)) return kindOf(Id::truetype);
    // Embedded OpenType: a header whose version is one of the three that exist and whose magic number 0x504C sits at 34.
    if (has(s, 34, "LP"sv) && (le32(s, 8) == 0x00010000 || le32(s, 8) == 0x00020001 || le32(s, 8) == 0x00020002))
        return kindOf(Id::eot);
    if (has(s, 0, "wOFF"sv) && (has(s, 4, "\x00\x01\x00\x00"sv) || has(s, 4, "OTTO"sv) || has(s, 4, "true"sv)))
        return kindOf(Id::woff);
    if (has(s, 0, "wOF2"sv)) return kindOf(Id::woff2);
    if (zlibHeader(s) && !classifyText(head, size <= head.size()).text()) return kindOf(Id::zlib);   // "x^" can open a sentence
    return nullptr;
}

std::vector<std::wstring_view> kindNames() {
    std::vector<std::wstring_view> names;
    for (const auto& kind : table)
        if (std::ranges::find(names, kind.name) == names.end()) names.push_back(kind.name);
    for (const auto flavor : {Flavor::plain, Flavor::json, Flavor::xml, Flavor::html, Flavor::comma, Flavor::semicolon,
                              Flavor::tab, Flavor::pipe})
        names.push_back(flavorName(flavor));
    return names;
}
}
