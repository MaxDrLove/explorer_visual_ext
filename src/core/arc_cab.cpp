#include "arc_formats.h"

namespace eve::arc {
bool looksLikeCab(Bytes prefix) noexcept {
    const View v(prefix);
    return prefix.size() >= 36 && v.text(0, 4) == "MSCF"sv && v.u8(25) == 1;
}

namespace {
constexpr size_t kWindow = 64 * 1024, kFileFixed = 16, kNameMax = 256;
constexpr unsigned kFolderProbe = 256;

// A sliding read window over the CFFILE table, which can be megabytes long.
class Window {
public:
    explicit Window(Source& src) : src_(src) {}
    Result<View> at(uint64_t offset, size_t need) {
        if (offset < base_ || offset - base_ + need > data_.size()) {
            auto fresh = src_.readUpTo(offset, kWindow);
            if (!fresh) return std::unexpected(fresh.error());
            data_ = std::move(*fresh);
            base_ = offset;
        }
        return View(data_).sub(offset - base_);
    }

private:
    Source& src_;
    Buffer data_;
    uint64_t base_{UINT64_MAX};
};

const wchar_t* method(unsigned type) noexcept {
    switch (type & 0xf) {
    case 0: return L" (stored)";
    case 1: return L" (MSZIP)";
    case 2: return L" (Quantum)";
    case 3: return L" (LZX)";
    default: return L"";
    }
}
}

Result<void> listCab(archive::Listing& listing, const IByteStream& stream, Language language,
                     const Limits& limits) try {
    Source src(stream, limits);
    auto head = src.readUpTo(0, kWindow);
    if (!head || !looksLikeCab(*head)) return fail("Invalid or unsupported cabinet file");
    const View v(*head);
    const uint64_t cabinetSize = v.le32(8), filesAt = v.le32(16);
    const unsigned folders = v.le16(26), files = v.le16(28), flags = v.le16(30), index = v.le16(34);
    uint64_t at = 36;
    unsigned folderReserve = 0;
    if (flags & 4) {
        folderReserve = v.u8(38);
        at = 40 + uint64_t(v.le16(36));
    }
    for (const unsigned name : {1u, 1u, 2u, 2u}) {   // previous and next cabinet: name and disk label
        if (!(flags & name)) continue;
        const auto rest = v.text(at, 256 + 1);
        const auto end = rest.find('\0');
        if (end == rest.npos) return fail("Invalid or unsupported cabinet file");
        at += end + 1;
    }
    const auto folderSize = 8 + uint64_t(folderReserve);
    // The CFFILE entries sit between the CFFOLDER table and the first data block.
    if (filesAt < 36 || filesAt >= src.size() || filesAt < at + folders * folderSize)
        return fail("Invalid or unsupported cabinet file");
    uint64_t tableEnd = src.size();
    if (folders > 0 && v.has(at, 8)) {
        if (const uint64_t data = v.le32(at); data > filesAt && data < tableEnd) tableEnd = data;
    }

    const wchar_t* compression = nullptr;
    for (unsigned i = 0; i < std::min<unsigned>(folders, kFolderProbe); ++i) {
        const auto entry = at + i * folderSize;
        if (!v.has(entry, 8)) break;
        const auto kind = method(v.le16(entry + 6));
        if (compression && std::wstring_view(compression) != kind) {
            compression = L"";
            break;
        }
        compression = kind;
    }

    Window window(src);
    uint64_t position = filesAt;
    size_t listed = 0;
    auto reason = std::optional<Partial>{};
    for (; listed < files; ++listed) {
        if (listed >= limits.entries || listing.nodes >= archive::maxNodes) {
            reason = Partial::tooMany;
            break;
        }
        auto view = window.at(position, kFileFixed + kNameMax + 1);
        if (!view) {
            reason = src.spent() ? Partial::scanLimit : Partial::damaged;
            break;
        }
        const auto raw = view->text(kFileFixed, kNameMax + 1);
        const auto end = raw.find('\0');
        if (!view->has(0, kFileFixed) || end == raw.npos) {
            reason = Partial::damaged;
            break;
        }
        const auto name = raw.substr(0, end);
        if (position + kFileFixed + end + 1 > tableEnd) {   // the declared count exceeds the table
            reason = Partial::damaged;
            break;
        }
        const auto path = archive::decodeName(name, CP_ACP);   // before the separator test: 0x5C can trail a double-byte character
        const bool directory = !path.empty() && (path.back() == L'\\' || path.back() == L'/');
        if (!archive::add(listing, path, directory, directory ? 0 : view->le32(0)))
            return fail("Archive is too complex");
        position += kFileFixed + end + 1;
    }
    if (listed == 0 && !reason) return fail("Empty archive");
    if (listed == 0) return fail("Invalid or unsupported cabinet file");

    listing.format = L"CAB"s + (compression ? compression : L"");
    if (reason) notePartial(listing, language, *reason);
    else if (cabinetSize > src.size()) notePartial(listing, language, Partial::damaged);
    if (flags & 3)
        appendNote(listing, std::format(L"{} {}", language.text(L"Multi-cabinet set: part"), index + 1));
    return {};
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported cabinet file", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
}
}
