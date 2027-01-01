#include "sevenzip_archive.h"
#include "archive_tree.h"
#include "lzma_io.h"
#include "tools.h"
#include <7z.h>
#include <7zCrc.h>
#include <Lzma2Dec.h>
#include <LzmaDec.h>
#include <cstring>

namespace eve::sevenzip {
namespace {
constexpr std::string_view signature{"7z\xBC\xAF\x27\x1C", 6};
constexpr UInt32 methodCopy = 0, methodLzma = 0x030101, methodLzma2 = 0x21, methodAes = 0x06F10701;
constexpr size_t headerPerBlock = 64 * MiB, headerBudget = 192 * MiB;   // memory the archive header may use
constexpr size_t decodePerBlock = 128 * MiB, decodeBudget = 256 * MiB;  // memory an extraction may use
constexpr uint64_t maxPrefix = 64 * MiB, maxWholeFolder = 48 * MiB;
constexpr size_t maxNameUnits = 65536;
static_assert(sizeof(wchar_t) == sizeof(UInt16));

uint64_t littleEndian64(const Buffer& data, size_t offset) {
    uint64_t value = 0;
    for (size_t i = 8; i-- > 0;) value = value << 8 | std::to_integer<uint64_t>(data[offset + i]);
    return value;
}

// AES-encrypted headers cannot be opened by the SDK: it fails on the coder. The tell-tale is the AES method id inside
// the small encoded-header record that the start header points to.
bool encryptedHeader(const IByteStream& stream) {
    constexpr size_t startSize = 32;
    constexpr std::array<std::byte, 4> aes{std::byte{0x06}, std::byte{0xF1}, std::byte{0x07}, std::byte{0x01}};
    if (stream.size() < startSize) return false;
    const auto start = stream.read(0, startSize);
    if (!start) return false;
    const uint64_t offset = littleEndian64(*start, 12), size = littleEndian64(*start, 20);
    if (size == 0 || size > MiB || offset > stream.size() - startSize || size > stream.size() - startSize - offset)
        return false;
    const auto header = stream.read(startSize + offset, static_cast<size_t>(size));
    return header && std::ranges::search(*header, aes).begin() != header->end();
}

// Decodes the first `outSize` bytes of a single-coder folder straight into `out`, which doubles as the dictionary.
SRes decodePrefix(UInt32 method, const Byte* props, unsigned propsSize, UInt64 inSize, ILookInStreamPtr in, Byte* out,
                  size_t outSize, ISzAllocPtr alloc) {
    SRes res = SZ_OK;
    if (method == methodCopy) {
        size_t done = 0;
        while (done < outSize && res == SZ_OK) {
            const void* source = nullptr;
            size_t count = std::min<UInt64>({outSize - done, inSize, 1 << 18});
            if (count == 0) return SZ_ERROR_INPUT_EOF;
            res = ILookInStream_Look(in, &source, &count);
            if (res != SZ_OK) break;
            if (count == 0) return SZ_ERROR_INPUT_EOF;
            std::memcpy(out + done, source, count);
            done += count;
            inSize -= count;
            res = ILookInStream_Skip(in, count);
        }
        return res;
    }
    const bool two = method == methodLzma2;
    CLzma2Dec lzma2{};
    CLzmaDec lzma{};
    CLzmaDec& decoder = two ? lzma2.decoder : lzma;
    LzmaDec_CONSTRUCT(&decoder)
    if (two) {
        if (propsSize != 1) return SZ_ERROR_DATA;
        res = Lzma2Dec_AllocateProbs(&lzma2, props[0], alloc);
    } else {
        res = LzmaDec_AllocateProbs(&lzma, props, propsSize, alloc);
    }
    if (res != SZ_OK) return res;
    decoder.dic = out;
    decoder.dicBufSize = outSize;
    if (two) Lzma2Dec_Init(&lzma2);
    else LzmaDec_Init(&lzma);
    while (decoder.dicPos < outSize) {
        const void* source = nullptr;
        size_t available = std::min<UInt64>(inSize, 1 << 18);
        res = ILookInStream_Look(in, &source, &available);
        if (res != SZ_OK) break;
        SizeT used = available;
        const SizeT before = decoder.dicPos;
        ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;
        res = two ? Lzma2Dec_DecodeToDic(&lzma2, outSize, static_cast<const Byte*>(source), &used, LZMA_FINISH_ANY, &status)
                  : LzmaDec_DecodeToDic(&lzma, outSize, static_cast<const Byte*>(source), &used, LZMA_FINISH_ANY, &status);
        inSize -= used;
        if (res != SZ_OK || decoder.dicPos == outSize) break;
        if (status == LZMA_STATUS_FINISHED_WITH_MARK || (used == 0 && decoder.dicPos == before)) {
            res = SZ_ERROR_DATA;
            break;
        }
        res = ILookInStream_Skip(in, used);
        if (res != SZ_OK) break;
    }
    LzmaDec_FreeProbs(&decoder, alloc);
    return res;
}
}

struct Archive::Impl {
    std::shared_ptr<IByteStream> stream;
    lzma::Allocator allocator{headerPerBlock, headerBudget};
    lzma::Input input;
    CSzArEx db{};
    uint64_t deadline;
    bool opened{}, encryptedNames{}, damaged{}, timedOut{}, limited{};
    std::vector<Entry> entries;
    Impl(std::shared_ptr<IByteStream> source, uint64_t limit)
        : stream(std::move(source)), input(*stream, limit), deadline(limit) {
        SzArEx_Init(&db);
    }
    ~Impl() {
        if (opened) SzArEx_Free(&db, allocator.get());
    }
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    void list(size_t maxEntries) {
        const size_t count = std::min<size_t>(db.NumFiles, maxEntries);
        limited = db.NumFiles > maxEntries;
        std::vector<uint8_t> aesFolder(db.db.NumFolders);
        for (UInt32 f = 0; f < db.db.NumFolders; ++f) {
            CSzData coders{db.db.CodersData + db.db.FoCodersOffsets[f],
                           db.db.FoCodersOffsets[f + 1] - db.db.FoCodersOffsets[f]};
            CSzFolder folder;
            if (SzGetNextFolderItem(&folder, &coders) != SZ_OK) continue;
            for (UInt32 c = 0; c < folder.NumCoders; ++c)
                if (folder.Coders[c].MethodID == methodAes) aesFolder[f] = 1;
        }
        entries.reserve(count);
        std::vector<UInt16> name;
        for (size_t i = 0; i < count; ++i) {
            if ((i & 0xFF) == 0xFF && GetTickCount64() > deadline) {
                timedOut = true;
                break;
            }
            Entry entry;
            const size_t units = SzArEx_GetFileNameUtf16(&db, i, nullptr);
            if (units > 1 && units <= maxNameUnits) {
                name.resize(units);
                SzArEx_GetFileNameUtf16(&db, i, name.data());
                entry.name = archive::decodeName(narrow({reinterpret_cast<const wchar_t*>(name.data()), units - 1}));
            }
            entry.directory = SzArEx_IsDir(&db, i) != 0;
            entry.size = entry.directory ? 0 : SzArEx_GetFileSize(&db, i);
            const UInt32 folder = db.FileToFolder[i];
            entry.encrypted = folder != static_cast<UInt32>(-1) && aesFolder[folder];
            entries.push_back(std::move(entry));
        }
    }
};

Archive::Archive(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
Archive::Archive(Archive&&) noexcept = default;
Archive& Archive::operator=(Archive&&) noexcept = default;
Archive::~Archive() = default;

bool looksLike7z(Bytes prefix) noexcept { return chars(prefix).starts_with(signature); }

Result<Archive> Archive::open(std::shared_ptr<IByteStream> stream, size_t maxEntries, unsigned budgetMs) try {
    if (!stream) return fail("Invalid or unsupported 7z archive");
    lzma::initTables();
    auto impl = std::make_unique<Impl>(std::move(stream), GetTickCount64() + budgetMs);
    const SRes res = SzArEx_Open(&impl->db, impl->input.look(), impl->allocator.get(), impl->allocator.get());
    if (res == SZ_OK) {
        impl->opened = true;
        impl->list(maxEntries);
    } else if (res == SZ_ERROR_NO_ARCHIVE) {
        return fail("Invalid or unsupported 7z archive");
    } else if (res == SZ_ERROR_MEM) {
        return fail("Archive is too complex", E_OUTOFMEMORY);
    } else if (impl->input.timedOut()) {
        impl->timedOut = true;
    } else if (res == SZ_ERROR_UNSUPPORTED) {
        if (!encryptedHeader(*impl->stream)) return fail("Invalid or unsupported 7z archive");
        impl->encryptedNames = true;
    } else {
        impl->damaged = true;
    }
    return Archive(std::move(impl));
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
} catch (const std::exception&) {
    return fail("Invalid or unsupported 7z archive");
}

std::span<const Entry> Archive::entries() const noexcept { return impl_->entries; }
bool Archive::encryptedNames() const noexcept { return impl_->encryptedNames; }
bool Archive::damaged() const noexcept { return impl_->damaged; }
bool Archive::timedOut() const noexcept { return impl_->timedOut; }
bool Archive::limited() const noexcept { return impl_->limited; }

Result<Buffer> Archive::extract(size_t index, size_t limit, uint64_t reach, unsigned budgetMs) const try {
    Impl& m = *impl_;
    if (index >= m.entries.size() || m.entries[index].directory) return fail("Corrupt archive entry");
    const Entry& entry = m.entries[index];
    if (entry.encrypted) return fail("Encrypted archive entry", E_ACCESSDENIED);
    if (entry.size > limit) return fail("Archive entry too large", E_OUTOFMEMORY);
    if (entry.size == 0) return Buffer{};
    CSzArEx& db = m.db;
    const UInt32 folder = db.FileToFolder[index];
    if (folder == static_cast<UInt32>(-1)) return fail("Corrupt archive entry");
    const Byte* const coders = db.db.CodersData + db.db.FoCodersOffsets[folder];
    CSzData coderList{coders, db.db.FoCodersOffsets[folder + 1] - db.db.FoCodersOffsets[folder]};
    CSzFolder layout;
    if (SzGetNextFolderItem(&layout, &coderList) != SZ_OK) return fail("Invalid or unsupported 7z archive");
    for (UInt32 c = 0; c < layout.NumCoders; ++c)
        if (layout.Coders[c].MethodID == methodAes) return fail("Encrypted archive entry", E_ACCESSDENIED);
    const uint64_t offset = db.UnpackPositions[index] - db.UnpackPositions[db.FolderToFile[folder]];
    m.input.setDeadline(GetTickCount64() + budgetMs);
    lzma::Allocator allocator(decodePerBlock, decodeBudget);
    Buffer content;
    SRes res;
    const CSzCoderInfo& first = layout.Coders[0];
    const bool plain = layout.NumCoders == 1 && layout.NumPackStreams == 1 && first.NumStreams == 1 &&
        (first.MethodID == methodCopy || first.MethodID == methodLzma || first.MethodID == methodLzma2);
    if (plain) {
        const uint64_t need = offset + entry.size;
        if (need < offset || need > std::min<uint64_t>(reach, maxPrefix))
            return fail("Archive entry too large", E_OUTOFMEMORY);
        content.resize(static_cast<size_t>(entry.size));
        const UInt32 pack = db.db.FoStartPackStreamIndex[folder];
        const UInt64 packPosition = db.db.PackPositions[pack];
        Buffer prefix(static_cast<size_t>(need));
        res = LookInStream_SeekTo(m.input.look(), db.dataPos + packPosition);
        if (res == SZ_OK)
            res = decodePrefix(first.MethodID, coders + first.PropsOffset, first.PropsSize,
                               db.db.PackPositions[pack + 1] - packPosition, m.input.look(),
                               reinterpret_cast<Byte*>(prefix.data()), prefix.size(), allocator.get());
        if (res == SZ_OK) {
            std::copy(prefix.begin() + static_cast<ptrdiff_t>(offset), prefix.end(), content.begin());
            if (SzBitWithVals_Check(&db.CRCs, index) && CrcCalc(content.data(), content.size()) != db.CRCs.Vals[index])
                res = SZ_ERROR_CRC;
        }
    } else {
        if (SzAr_GetFolderUnpackSize(&db.db, folder) > std::min<uint64_t>(reach, maxWholeFolder))
            return fail("Archive entry too large", E_OUTOFMEMORY);
        UInt32 block = static_cast<UInt32>(-1);
        Byte* buffer = nullptr;
        size_t bufferSize = 0, where = 0, length = 0;
        res = SzArEx_Extract(&db, m.input.look(), static_cast<UInt32>(index), &block, &buffer, &bufferSize, &where,
                             &length, allocator.get(), allocator.get());
        if (res == SZ_OK && length == entry.size) {
            const auto* from = reinterpret_cast<const std::byte*>(buffer + where);
            content.assign(from, from + length);
        } else if (res == SZ_OK) {
            res = SZ_ERROR_FAIL;
        }
        ISzAlloc_Free(allocator.get(), buffer);
    }
    if (res == SZ_OK) return content;
    if (m.input.timedOut()) return fail("Time limit reached", HRESULT_FROM_WIN32(ERROR_TIMEOUT));
    if (res == SZ_ERROR_MEM) return fail("Archive is too complex", E_OUTOFMEMORY);
    if (res == SZ_ERROR_UNSUPPORTED) return fail("Unsupported 7z compression method");
    return fail("Corrupt archive entry");
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
} catch (const std::exception&) {
    return fail("Invalid or unsupported 7z archive");
}
}
