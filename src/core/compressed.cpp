#include "archive_tree.h"
#include "card.h"
#include "graphics.h"
#include "groups.h"
#include "stream_bzip2.h"
#include "stream_card.h"
#include "stream_sniff.h"
#include "stream_zstd.h"
#include "tar.h"
#include "tools.h"
#include <cctype>
#include <chrono>
#include <optional>

// bzip2 and Zstandard files and their tar variants, never extracted to disk. The stream is decompressed just far
// enough to tell what it holds: a tar payload is listed as a folder tree, anything else gets a card with what the
// stream says about itself (sizes, format, recognised content) and, for text, its first lines.
namespace eve {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using stream::Content;

constexpr size_t pullSize = 64 * 1024;          // compressed bytes per ranged read
constexpr size_t headLimit = 64 * 1024;         // decompressed bytes kept to recognise the payload
constexpr size_t tarHeader = 512;
constexpr uint64_t listBudget = 256 * MiB;      // decompressed bytes fed to the tar reader
constexpr auto listTime = 2s;
constexpr uint64_t countBudget = 8 * MiB;       // decompressed bytes decoded to report an unpacked size
constexpr auto countTime = 150ms;
constexpr uint64_t minWork = 256 * 1024;        // a payload this small is always decoded whole, however slow the machine
constexpr auto walkTime = 80ms;                 // reading Zstandard frame headers to add up the unpacked size
constexpr auto hardTime = 2s;                   // wall-clock cap for any input, even one that produces no output
constexpr size_t cardLines = 20, lineWidth = 200;

enum class Codec { bzip2, zstd };
enum class Note { none, large, incomplete, damaged, dictionary, window };
enum class Ending { finished, stopped, budget, truncated, corrupt, dictionary, window };

std::string lowered(std::string_view text) {
    std::string out(text);
    for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}
bool isBzip2(std::string_view ext) {
    const auto e = lowered(ext);
    return e == ".bz2" || e == ".tbz2";
}
bool namesTar(std::string_view ext) {
    const auto e = lowered(ext);
    return e == ".tbz2" || e == ".tzst";
}
std::wstring tr(Language language, std::wstring_view english) { return std::wstring(language.text(english)); }

struct Analysis {
    Codec codec{};
    uint64_t packed{};
    unsigned level{};          // bzip2 block size, in units of 100 kB
    uint64_t window{};         // Zstandard window size in bytes; 0 when unknown
    bool checksum{};
    uint32_t dictionary{};     // dictionary id the stream asks for; 0 when none
    std::wstring format;       // "bzip2 (level 9)", "Zstandard (window 8 MiB, checksum)"
    bool tree{};               // the payload is a tar archive, listed in `listing`
    archive::Listing listing;
    bool decoded{};            // `content` and `lines` describe real payload bytes
    Content content{Content::binary};
    std::vector<std::wstring> lines;
    uint64_t unpacked{};
    bool sized{}, exact{};     // `unpacked` is known; it is a lower bound unless `exact`
    std::wstring note;
};

std::wstring windowText(uint64_t window, Language language) {
    if (window >= MiB && window < 1024 * MiB && window % MiB == 0)
        return std::format(L"{} {}", window / MiB, language.text(L"MiB"));
    return sizeText(window, language);
}
std::wstring formatText(const Analysis& a, Language language) {
    if (a.codec == Codec::bzip2) return std::format(L"bzip2 ({} {})", language.text(L"level"), a.level);
    std::wstring inside;
    if (a.window) inside = std::format(L"{} {}", language.text(L"window"), windowText(a.window, language));
    if (a.checksum) inside += (inside.empty() ? L"" : L", ") + tr(language, L"checksum");
    return inside.empty() ? L"Zstandard" : std::format(L"Zstandard ({})", inside);
}
std::wstring noteText(Note note, bool tree, Language language) {
    switch (note) {
    case Note::none: return {};
    case Note::large: return tr(language, L"Partial listing: archive is large");
    case Note::incomplete:
        return tr(language, tree ? L"Partial listing: the file is incomplete" : L"The compressed data ends unexpectedly");
    case Note::damaged:
        return tr(language, tree ? L"Partial listing: the data is damaged" : L"The compressed data is damaged");
    case Note::dictionary: return tr(language, L"Needs a dictionary");
    case Note::window: return tr(language, L"Window too large to preview");
    }
    return {};
}
std::wstring unpackedText(const Analysis& a, Language language) {
    return a.sized ? (a.exact ? L"" : L"> ") + sizeText(a.unpacked, language) : std::wstring{};
}

Ending convert(stream::BzipOutcome outcome) {
    switch (outcome) {
    case stream::BzipOutcome::finished: return Ending::finished;
    case stream::BzipOutcome::stopped: return Ending::stopped;
    case stream::BzipOutcome::budget: return Ending::budget;
    case stream::BzipOutcome::truncated: return Ending::truncated;
    case stream::BzipOutcome::corrupt: break;
    }
    return Ending::corrupt;
}
Ending convert(stream::ZstdOutcome outcome) {
    switch (outcome) {
    case stream::ZstdOutcome::finished: return Ending::finished;
    case stream::ZstdOutcome::stopped: return Ending::stopped;
    case stream::ZstdOutcome::budget: return Ending::budget;
    case stream::ZstdOutcome::truncated: return Ending::truncated;
    case stream::ZstdOutcome::dictionary: return Ending::dictionary;
    case stream::ZstdOutcome::window: return Ending::window;
    case stream::ZstdOutcome::corrupt: break;
    }
    return Ending::corrupt;
}

// One pass over the stream: the compressed bytes are pulled in ranged reads and the decompressed bytes are pushed
// into a tar reader or kept as the head of a plain payload, whichever the first block says it is.
class Job {
public:
    Job(const Document& doc, Analysis& out) : doc_(doc), out_(out), language_(doc.language), tarName_(namesTar(doc.extension)) {
        out_.codec = isBzip2(doc.extension) ? Codec::bzip2 : Codec::zstd;
        out_.packed = doc.stream->size();
    }
    void run() {
        Ending ending = Ending::finished;
        bool trailing = false;
        if (out_.codec == Codec::bzip2) {
            out_.level = doc_.data.size() > 3 ? octet(doc_.data, 3) - '0' : 0;
            out_.format = formatText(out_, language_);
            stream::BzipInfo info;
            ending = convert(stream::bzip2Decode([this] { return pull(); }, [this](Bytes bytes) { return push(bytes); },
                                                 listBudget + headLimit, &info));
            trailing = info.trailing;
        } else {
            const auto first = stream::zstdFirstFrame(*doc_.stream);
            if (first.status == stream::ZstdHeaderStatus::ok || first.status == stream::ZstdHeaderStatus::window) {
                out_.window = first.frame.windowSize;
                out_.checksum = first.frame.checksum;
                out_.dictionary = first.frame.dictionary;
            }
            out_.format = formatText(out_, language_);
            if (first.status == stream::ZstdHeaderStatus::window) ending = Ending::window;
            else if (out_.dictionary) ending = Ending::dictionary;
            else {
                stream::ZstdInfo info;
                ending = convert(stream::zstdDecode([this] { return pull(); }, [this](Bytes bytes) { return push(bytes); },
                                                    listBudget + headLimit, &info));
                trailing = info.trailing;
            }
        }
        // Input that stopped being delivered can end on a frame boundary, which the decoders take for a complete file.
        if ((expired_ || failed_) && ending == Ending::finished) ending = Ending::truncated;
        conclude(ending, trailing);
    }

private:
    enum class Mode { undecided, tar, plain };

    Bytes pull() {
        if (!delivered_) {
            delivered_ = true;
            at_ = doc_.data.size();
            return doc_.data;
        }
        if (Clock::now() - start_ >= hardTime) {
            expired_ = true;
            return {};
        }
        const uint64_t size = doc_.stream->size();
        if (at_ >= size) return {};
        auto got = doc_.stream->read(at_, static_cast<size_t>(std::min<uint64_t>(pullSize, size - at_)));
        if (!got || got->empty()) {
            failed_ = true;
            return {};
        }
        at_ += got->size();
        chunk_ = std::move(*got);
        return chunk_;
    }

    bool push(Bytes bytes) {
        total_ += bytes.size();
        const bool fresh = mode_ == Mode::undecided;
        if (fresh || head_.size() < headLimit)
            head_.insert(head_.end(), bytes.begin(),
                         bytes.begin() + (fresh ? bytes.size() : std::min(bytes.size(), headLimit - head_.size())));
        if (fresh) {
            if (head_.size() < tarHeader) return true;
            decide();
        } else if (mode_ == Mode::tar) {
            (void)reader_->feed(bytes);
        }
        const auto elapsed = Clock::now() - start_;
        const bool slow = total_ >= minWork;
        if (mode_ == Mode::tar) return !reader_->finished() && total_ < listBudget && !(slow && elapsed >= listTime);
        return total_ < countBudget && !(slow && elapsed >= countTime);
    }

    // A tar payload is recognised by its first block or by the file name (.tbz2, .tzst).
    void decide() {
        if (!tarName_ && !archive::TarReader::looksLikeHeader(head_)) {
            mode_ = Mode::plain;
            return;
        }
        reader_.emplace(out_.listing);
        (void)reader_->feed(head_);
        if (reader_->damaged() && reader_->entries() == 0) {   // named like a tar archive but it is not one
            reader_.reset();
            out_.listing = {};
            mode_ = Mode::plain;
            return;
        }
        mode_ = Mode::tar;
    }

    Note treeNote(Ending ending, bool trailing) const {
        if (reader_->damaged()) return Note::damaged;
        if (reader_->finished()) return reader_->entries() >= archive::maxEntries ? Note::large : Note::none;
        switch (ending) {
        case Ending::stopped:
        case Ending::budget: return Note::large;
        case Ending::truncated: return expired_ ? Note::large : Note::incomplete;
        case Ending::corrupt: return Note::damaged;
        case Ending::dictionary: return Note::dictionary;
        case Ending::window: return Note::window;
        case Ending::finished: break;
        }
        // The stream ended normally but the archive inside it stops in the middle of an entry.
        const bool cutShort = reader_->skippable() > 0 || reader_->wanted() != tarHeader;
        return trailing || cutShort ? Note::incomplete : Note::none;
    }

    static Note plainNote(Ending ending) {
        switch (ending) {
        case Ending::truncated: return Note::incomplete;
        case Ending::corrupt: return Note::damaged;
        case Ending::dictionary: return Note::dictionary;
        case Ending::window: return Note::window;
        default: return Note::none;
        }
    }

    void conclude(Ending ending, bool trailing) {
        if (mode_ == Mode::undecided) mode_ = Mode::plain;   // less than one tar block came out
        if (mode_ == Mode::tar) {
            out_.tree = true;
            out_.note = noteText(treeNote(ending, trailing), true, language_);
            out_.listing.format = L"TAR + " + out_.format;
            out_.listing.note = out_.note;
            return;
        }
        out_.note = noteText(expired_ && ending == Ending::truncated ? Note::none : plainNote(ending), false, language_);
        const Bytes head = Bytes(head_).first(std::min(head_.size(), headLimit));
        out_.decoded = !head_.empty() || ending == Ending::finished;
        if (out_.decoded) {
            out_.content = stream::sniffContent(head);
            if (stream::isText(out_.content))
                for (const auto& line : stream::textLines(head, out_.content, cardLines, lineWidth))
                    out_.lines.push_back(archive::decodeName(line, 1252));
        }
        out_.unpacked = total_;
        out_.exact = ending == Ending::finished;
        out_.sized = out_.exact || total_ > 0;
        const bool healthy = ending == Ending::stopped || ending == Ending::dictionary || ending == Ending::window;
        if (!out_.exact && out_.codec == Codec::zstd && healthy) {
            const auto declared = stream::zstdUnpackedSize(*doc_.stream, Clock::now() + walkTime);
            if (declared.value >= out_.unpacked && (declared.value > 0 || declared.exact)) {
                out_.unpacked = declared.value;
                out_.exact = declared.exact;
                out_.sized = true;
            }
        }
    }

    const Document& doc_;
    Analysis& out_;
    Language language_;
    bool tarName_;
    Clock::time_point start_ = Clock::now();
    bool delivered_{}, expired_{}, failed_{};
    uint64_t at_{}, total_{};
    Buffer chunk_, head_;
    Mode mode_ = Mode::undecided;
    std::optional<archive::TarReader> reader_;
};

Result<std::shared_ptr<const Analysis>> analyse(const Document& doc) try {
    if (doc.cache) return std::static_pointer_cast<const Analysis>(doc.cache);
    auto made = std::make_shared<Analysis>();
    Job(doc, *made).run();
    doc.cache = made;
    return made;
} catch (const wil::ResultException& e) {
    return fail("Cannot read the compressed stream", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Compressed stream is too complex", E_OUTOFMEMORY);
}

CardSpec cardOf(const Document& doc, const Analysis& a) {
    const auto language = doc.language;
    CardSpec card;
    card.title = tr(language, a.codec == Codec::bzip2 ? L"bzip2 compressed data" : L"Zstandard compressed data");
    auto& rows = card.rows;
    rows.push_back({L"Format", a.format});
    rows.push_back({tr(language, L"Packed"), sizeText(a.packed, language)});
    if (a.sized) rows.push_back({tr(language, L"Unpacked"), unpackedText(a, language)});
    if (a.dictionary) rows.push_back({tr(language, L"Dictionary"), std::format(L"ID {}", a.dictionary)});
    if (a.decoded) rows.push_back({tr(language, L"Content"), tr(language, stream::contentName(a.content))});
    if (!a.note.empty()) rows.push_back({tr(language, L"Note"), a.note});
    if (!a.lines.empty()) {
        rows.push_back({});
        for (size_t i = 0; i < a.lines.size(); ++i) rows.push_back({std::to_wstring(i + 1), a.lines[i]});
    }
    return card;
}

class CompressedStreamHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "CompressedStreamHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override { return groups::compressedStream; }
    bool probe(std::string_view ext, Bytes prefix) const override {
        try {
            return isBzip2(ext) ? stream::looksLikeBzip2(prefix) : stream::looksLikeZstd(prefix);
        } catch (...) {
            return false;
        }
    }
    Result<Bitmap> render_thumbnail(const Document& d, UINT side) const override {
        auto analysis = analyse(d);
        if (!analysis) return std::unexpected(analysis.error());
        const auto& a = **analysis;
        if (a.tree) return archive::renderThumbnail(d, a.listing, side);
        const auto card = cardOf(d, a);
        if (side < 128) return drawCard(d, side, false, card);
        auto bitmap = drawCard(d, side, true, card);
        if (bitmap) stampBadge(*bitmap, d);
        return bitmap;
    }
    Result<PreviewPage> render_preview_page(const Document& d, UINT side, size_t first) const override {
        auto analysis = analyse(d);
        if (!analysis) return std::unexpected(analysis.error());
        const auto& a = **analysis;
        if (a.tree) return archive::renderPage(d, a.listing, side, first);
        auto bitmap = drawCard(d, side, true, cardOf(d, a));
        if (!bitmap) return std::unexpected(bitmap.error());
        return PreviewPage{std::move(*bitmap)};
    }
    Result<Bitmap> render_preview(const Document& d, UINT side) const override {
        auto page = render_preview_page(d, side, 0);
        if (!page) return std::unexpected(page.error());
        return std::move(page->bitmap);
    }
    Result<Properties> read_properties(const Document& d) const override {
        auto analysis = analyse(d);
        if (!analysis) return std::unexpected(analysis.error());
        const auto& a = **analysis;
        const auto language = d.language;
        Properties p;
        if (a.tree) {
            p = archive::properties(d, a.listing);
        } else {
            std::wstring comment = a.decoded ? tr(language, stream::contentName(a.content)) : a.format;
            if (a.sized) comment += L" | " + unpackedText(a, language);
            p.comment = std::move(comment);
            p.details.emplace_back(L"Format", a.format);
            if (a.decoded) p.details.emplace_back(tr(language, L"Content"), tr(language, stream::contentName(a.content)));
            if (!a.note.empty()) p.details.emplace_back(tr(language, L"Note"), a.note);
        }
        p.details.emplace(p.details.begin(), tr(language, L"Compressed size"), sizeText(a.packed, language));
        if (!a.tree && a.sized)
            p.details.emplace(p.details.begin() + 1, tr(language, L"Uncompressed size"), unpackedText(a, language));
        return p;
    }
};
}
const IFormatHandler& compressedStream() { static CompressedStreamHandler h; return h; }

namespace stream {
Result<CardSpec> streamCard(const Document& doc) {
    auto analysis = analyse(doc);
    if (!analysis) return std::unexpected(analysis.error());
    return cardOf(doc, **analysis);
}
Result<std::shared_ptr<const archive::Listing>> streamListing(const Document& doc) {
    auto analysis = analyse(doc);
    if (!analysis) return std::unexpected(analysis.error());
    if (!(*analysis)->tree) return std::shared_ptr<const archive::Listing>{};
    return std::shared_ptr<const archive::Listing>(*analysis, &(*analysis)->listing);
}
}
}
