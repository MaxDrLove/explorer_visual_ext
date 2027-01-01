#include "archive_tree.h"
#include "groups.h"
#include "lzma_xz.h"
#include "rar_reader.h"
#include "sevenzip_archive.h"
#include "tar.h"
#include "tools.h"

// RAR, 7z and xz / tar.xz containers: folder and file listings read with ranged reads, never extracted to disk.
namespace eve {
namespace {
constexpr uint64_t xzOutputLimit = 256 * MiB;   // decoded bytes a .tar.xz listing may consume
constexpr unsigned xzBudgetMs = 2000;
constexpr unsigned listBudgetMs = 2000;         // reading the headers and building the tree share this budget
constexpr size_t tarBlock = 512;

enum class Kind : uint8_t { none, rar, sevenZip, xz };

Kind kindOf(Bytes prefix) noexcept {
    if (rar::looksLikeRar(prefix)) return Kind::rar;
    if (sevenzip::looksLike7z(prefix)) return Kind::sevenZip;
    if (xz::looksLikeXz(prefix)) return Kind::xz;
    return Kind::none;
}

// The preview shows one faint line under the summary, so the notes are joined into that line.
struct Notes {
    Language language;
    std::vector<std::wstring> lines;
    void add(std::wstring_view english) {
        const std::wstring text(language.text(english));
        if (std::ranges::find(lines, text) == lines.end()) lines.push_back(text);
    }
    void encryptedNames() { add(L"Encrypted file names"); }
    void multiVolume() { add(L"Multi-volume archive: only this part is listed"); }
    void damaged() { add(L"Truncated or damaged archive: the listing is partial"); }
    void tooMany() { add(L"Too many entries: the listing is partial"); }
    void tooBig() { add(L"Archive is too large: the listing is partial"); }
    void slow() { add(L"Time limit reached: the listing is partial"); }
    void complex() { add(L"Archive is too complex"); }
    [[nodiscard]] std::wstring line() const {
        std::wstring text;
        for (const auto& note : lines) {
            if (!text.empty()) text += L" | ";
            text += note;
        }
        return text;
    }
};

Result<archive::Listing> listRar(const Document& doc) try {
    const auto deadline = GetTickCount64() + listBudgetMs;
    auto packed = rar::read(*doc.stream, archive::maxEntries);
    if (!packed) return std::unexpected(packed.error());
    archive::Listing listing;
    listing.format = packed->version == 5 ? L"RAR5" : L"RAR4";
    Notes notes{doc.language, {}};
    bool split = false, late = false;
    size_t done = 0;
    for (const auto& entry : packed->entries) {
        if ((++done & 0xFF) == 0 && GetTickCount64() > deadline) {
            late = true;
            break;
        }
        split |= entry.split;
        if (!archive::add(listing, entry.name, entry.directory, entry.size, entry.encrypted))
            return fail("Archive is too complex");
    }
    switch (packed->stop) {
    case rar::Stop::end: break;
    case rar::Stop::encryptedNames: notes.encryptedNames(); break;
    case rar::Stop::damaged:
    case rar::Stop::truncated: notes.damaged(); break;
    case rar::Stop::limit: notes.tooMany(); break;
    case rar::Stop::time: notes.slow(); break;
    }
    if (late) notes.slow();
    if (packed->volume || packed->moreVolumes || split) notes.multiVolume();
    listing.note = notes.line();
    return listing;
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported RAR archive", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
}

Result<archive::Listing> list7z(const Document& doc) try {
    const auto deadline = GetTickCount64() + listBudgetMs;
    auto packed = sevenzip::Archive::open(doc.stream, archive::maxEntries);
    if (!packed) return std::unexpected(packed.error());
    archive::Listing listing;
    listing.format = L"7z";
    bool late = false;
    size_t done = 0;
    for (const auto& entry : packed->entries()) {
        if ((++done & 0xFF) == 0 && GetTickCount64() > deadline) {
            late = true;
            break;
        }
        if (!archive::add(listing, entry.name, entry.directory, entry.size, entry.encrypted))
            return fail("Archive is too complex");
    }
    Notes notes{doc.language, {}};
    if (packed->encryptedNames()) notes.encryptedNames();
    if (packed->damaged()) notes.damaged();
    if (packed->limited()) notes.tooMany();
    if (packed->timedOut() || late) notes.slow();
    listing.note = notes.line();
    return listing;
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported 7z archive", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
}

// Decides from the first tar block whether the decoded xz payload is a tar archive. A tar is fed to the listing
// reader as it is decoded; anything else stops the decoding at once.
class PayloadSniffer {
public:
    PayloadSniffer(archive::Listing& listing, bool emptyTarAllowed) : reader_(listing), emptyAllowed_(emptyTarAllowed) {}
    bool operator()(Bytes chunk) {
        if (mode_ == Mode::tar) return reader_.feed(chunk);
        if (mode_ == Mode::other) return false;
        head_.insert(head_.end(), chunk.begin(), chunk.end());
        if (head_.size() < tarBlock) return true;
        const Bytes block(head_.data(), tarBlock);
        const bool empty = std::ranges::all_of(block, [](std::byte b) { return b == std::byte{}; });
        mode_ = archive::TarReader::looksLikeHeader(block) || (empty && emptyAllowed_) ? Mode::tar : Mode::other;
        if (mode_ == Mode::other) return false;
        const Buffer first = std::move(head_);
        return reader_.feed(first);
    }
    void finish() noexcept {
        if (mode_ == Mode::unknown) mode_ = Mode::other;   // fewer than 512 bytes decoded
    }
    [[nodiscard]] bool tar() const noexcept { return mode_ == Mode::tar; }
    [[nodiscard]] const archive::TarReader& reader() const noexcept { return reader_; }
private:
    enum class Mode : uint8_t { unknown, tar, other };
    archive::TarReader reader_;
    Buffer head_;
    Mode mode_{Mode::unknown};
    bool emptyAllowed_;
};

std::wstring checkName(unsigned check) {
    switch (check) {
    case 1: return L"CRC32";
    case 4: return L"CRC64";
    case 10: return L"SHA-256";
    default: return std::format(L"#{}", check);
    }
}

Result<archive::Listing> listXz(const Document& doc) try {
    const xz::Info info = xz::inspect(*doc.stream);
    archive::Listing listing;
    PayloadSniffer payload(listing, doc.extension == ".txz");
    const xz::End end = xz::decode(*doc.stream, xzOutputLimit, xzBudgetMs, std::ref(payload));
    payload.finish();
    Notes notes{doc.language, {}};
    if (payload.tar()) {
        listing.format = L"TAR.XZ";
        const auto& reader = payload.reader();
        if (reader.damaged() || end == xz::End::damaged) notes.damaged();
        if (reader.finished() && !reader.damaged() &&
            (reader.entries() >= archive::maxEntries || listing.nodes >= archive::maxNodes))
            notes.tooMany();
        if (end == xz::End::limit) notes.tooBig();
        if (end == xz::End::time) notes.slow();
        if (end == xz::End::memory) notes.complex();
    } else {
        listing.format = L"XZ";
        if (!archive::add(listing, L"data", false, info.unpacked)) return fail("Archive is too complex");
        const Language language = doc.language;
        const std::wstring check = info.check == 0 ? std::wstring(language.text(L"No integrity check"))
                                                   : std::format(L"{} {}", language.text(L"Check"), checkName(info.check));
        notes.lines.push_back(std::format(L"{} {} | {}", language.text(L"Compressed size"),
                                          sizeText(info.packed, language), check));
        if (!info.indexed || end == xz::End::damaged) notes.damaged();
        if (end == xz::End::memory) notes.complex();
    }
    listing.note = notes.line();
    return listing;
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported XZ archive", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Archive is too complex", E_OUTOFMEMORY);
}

Result<archive::Listing> build(const Document& doc) {
    switch (kindOf(doc.data)) {
    case Kind::rar: return listRar(doc);
    case Kind::sevenZip: return list7z(doc);
    case Kind::xz: return listXz(doc);
    case Kind::none: break;
    }
    return fail("Content does not match extension");
}

Result<std::shared_ptr<const archive::Listing>> listing(const Document& doc) {
    return archive::cached(doc, [&] { return build(doc); });
}

class PackedArchiveHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "PackedArchiveHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override { return groups::packedArchive; }
    bool probe(std::string_view, Bytes data) const override { return kindOf(data) != Kind::none; }
    Result<Bitmap> render_thumbnail(const Document& d, UINT side) const override {
        auto list = listing(d);
        if (!list) return std::unexpected(list.error());
        return archive::renderThumbnail(d, **list, side);
    }
    Result<PreviewPage> render_preview_page(const Document& d, UINT side, size_t first) const override {
        auto list = listing(d);
        if (!list) return std::unexpected(list.error());
        return archive::renderPage(d, **list, side, first);
    }
    Result<Bitmap> render_preview(const Document& d, UINT side) const override {
        auto page = render_preview_page(d, side, 0);
        if (!page) return std::unexpected(page.error());
        return std::move(page->bitmap);
    }
    Result<Properties> read_properties(const Document& d) const override {
        auto list = listing(d);
        if (!list) return std::unexpected(list.error());
        return archive::properties(d, **list);
    }
};
}
const IFormatHandler& packedArchive() { static PackedArchiveHandler h; return h; }
}
