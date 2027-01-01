#include "dump.h"
#include "graphics.h"
#include "tools.h"
#include <mutex>
#include <optional>

namespace eve {
namespace {
using namespace dump;

template<class Body>
auto guarded(Body&& body) -> decltype(body()) try {
    return body();
} catch (const wil::ResultException& e) {
    return fail("Cannot draw the data preview", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory while drawing", E_OUTOFMEMORY);
} catch (const std::exception&) {
    return fail("Cannot draw the data preview", E_FAIL);
}

// The bytes of a file as the code viewer should read them: a byte order mark in front (the viewer only decodes UTF-16
// with one) and, for tables, pipes turned into tabs. Only what a read touches is copied.
class PatchedStream final : public IByteStream {
public:
    PatchedStream(std::shared_ptr<IByteStream> inner, std::string mark, bool pipes)
        : inner_(std::move(inner)), mark_(std::move(mark)), pipes_(pipes) {}
    [[nodiscard]] uint64_t size() const override { return inner_->size() + mark_.size(); }
    [[nodiscard]] Result<Buffer> read(uint64_t offset, size_t length) const override {
        const uint64_t total = size();
        if (offset > total || length > total - offset) return fail("Read outside the stream", E_INVALIDARG);
        Buffer out;
        out.reserve(length);
        for (uint64_t at = offset; at < mark_.size() && out.size() < length; ++at)
            out.push_back(static_cast<std::byte>(mark_[static_cast<size_t>(at)]));
        if (out.size() < length) {
            auto rest = inner_->read(offset + out.size() - mark_.size(), length - out.size());
            if (!rest) return std::unexpected(rest.error());
            if (pipes_) std::ranges::replace(*rest, std::byte{'|'}, std::byte{'\t'});
            out.insert(out.end(), rest->begin(), rest->end());
        }
        return out;
    }
    [[nodiscard]] wil::com_ptr<IStream> rewind() const override { return inner_->rewind(); }

private:
    std::shared_ptr<IByteStream> inner_;
    std::string mark_;
    bool pipes_;
};

// The name under which the code viewer treats a text flavor: JSON and markup get their colours, tables their grid.
std::string viewerExtension(const Document& doc, Flavor flavor) {
    switch (flavor) {
    case Flavor::json: return ".json";
    case Flavor::xml:
    case Flavor::html: return ".xaml";
    case Flavor::comma:
    case Flavor::semicolon: return ".csv";
    case Flavor::tab:
    case Flavor::pipe: return ".tsv";
    case Flavor::plain: break;
    }
    return doc.extension;
}

// Two private documents for the code viewer, one per way it is used. They are never the outer document: the viewer
// keeps its parsed text in Document::cache, which this handler's own profile occupies there.
void attachViewer(const Document& doc, Profile& profile, Bytes head) {
    const auto& text = profile.text;
    std::string mark;
    if (text.utf16() && !text.bom) mark = text.coding == Coding::utf16le ? "\xff\xfe"s : "\xfe\xff"s;
    const auto inner = [&](std::string extension, bool pipes) {
        auto document = std::make_shared<Document>();
        document->extension = std::move(extension);
        document->handler = &codeText();
        document->language = doc.language;
        document->data.reserve(mark.size() + head.size());
        for (const char c : mark) document->data.push_back(static_cast<std::byte>(c));
        document->data.insert(document->data.end(), head.begin(), head.end());
        if (pipes) std::ranges::replace(document->data, std::byte{'|'}, std::byte{'\t'});
        document->stream = doc.stream;
        if (doc.stream && (!mark.empty() || pipes)) document->stream = std::make_shared<PatchedStream>(doc.stream, mark, pipes);
        return document;
    };
    profile.viewer = inner(viewerExtension(doc, text.flavor), text.flavor == Flavor::pipe);
    profile.card = inner(doc.extension, false);
}

// What the format inspectors make of binary content. A program inside a .bin is found by what it holds, not by its name.
std::optional<binfo::Report> inspected(const Document& doc, uint64_t size, Bytes head) {
    if (doc.stream) return binfo::inspect(*doc.stream, size, head, doc.language);
    auto memory = IByteStream::fromMemory(doc.data);
    if (!memory) return std::nullopt;
    return binfo::inspect(**memory, size, head, doc.language);
}

// What the handler knows about the file, worked out once per document and kept in its cache.
Result<std::shared_ptr<const Profile>> profileOf(const Document& doc) {
    static std::mutex building;
    std::scoped_lock lock(building);
    if (doc.cache) return std::static_pointer_cast<const Profile>(doc.cache);
    auto profile = std::make_shared<Profile>();
    profile->size = doc.stream ? doc.stream->size() : doc.data.size();
    Buffer fetched;
    Bytes head = doc.data;
    if (head.empty() && doc.stream && profile->size) {
        auto read = doc.stream->read(0, static_cast<size_t>(std::min<uint64_t>(profile->size, sampleSize)));
        if (!read) return std::unexpected(read.error());
        fetched = std::move(*read);
        head = fetched;
    }
    head = head.first(std::min(head.size(), sampleSize));
    // A few formats end with their signature, which the sample only holds when it reaches the end of the file.
    Buffer last;
    Bytes tail = head.last(std::min<size_t>(head.size(), 8));
    if (profile->size > head.size() && profile->size >= 8 && doc.stream) {
        auto read = doc.stream->read(profile->size - 8, 8);
        if (read) {
            last = std::move(*read);
            tail = last;
        }
    }
    profile->kind = sniff(head, profile->size, tail);
    if (!profile->kind) profile->text = classifyText(head, profile->size <= head.size());
    profile->stats = measure(head);
    if (profile->text.text()) {
        attachViewer(doc, *profile, head);
    } else if (profile->size) {
        profile->report = inspected(doc, profile->size, head);
        (void)reportOf(*profile);   // lists the report's rows now, once, rather than on the first page
    }
    doc.cache = profile;
    return std::shared_ptr<const Profile>(std::move(profile));
}

// The pane's rectangle at the pane's DPI (pageSize() keeps the size only), or a square for thumbnails.
Viewport pageOf(const Document& doc, UINT side) noexcept {
    auto page = pageSize(doc, side);
    if (doc.view.width && doc.view.height) page.dpi = std::clamp<UINT>(doc.view.dpi, 96, 384);
    return page;
}

// The viewer documents follow the outer one: its language and the pane it is drawn for.
const Document& adopted(const std::shared_ptr<Document>& viewer, const Document& doc) noexcept {
    viewer->language = doc.language;
    viewer->view = doc.view;
    return *viewer;
}

// A picture stored in a .dat or .bin is shown as the picture, with the badge of the other image thumbnails.
std::optional<Bitmap> pictureCard(const Document& doc, const Profile& profile, UINT side) {
    if (!profile.kind || !profile.kind->image || !doc.stream || !profile.size || profile.size > maxInput)
        return std::nullopt;
    auto bytes = doc.stream->read(0, static_cast<size_t>(profile.size));
    if (!bytes) return std::nullopt;
    auto frame = decodeImage(*bytes);
    if (!frame) return std::nullopt;
    auto bitmap = scale(frame->get(), side);
    stampBadge(bitmap, doc);
    return bitmap;
}

std::wstring sizeLine(uint64_t size, const Language& language) {
    if (size < 1024) return bytesLine(size, language);
    return std::format(L"{} ({})", sizeText(size, language), bytesLine(size, language));
}

std::wstring typeName(const Profile& profile, const Language& language) {
    if (const auto* report = reportOf(profile); report && !report->kind.empty()) return report->kind;
    if (profile.kind) return std::wstring(language.text(profile.kind->name));
    if (profile.text.text()) return std::wstring(language.text(flavorName(profile.text.flavor)));
    return std::wstring(language.text(L"Binary data"));
}

void describe(const Document& doc, const Profile& profile, Properties& p) {
    const auto& language = doc.language;
    auto& details = p.details;
    const auto add = [&](std::wstring_view key, std::wstring value) {
        details.emplace_back(std::wstring(language.text(key)), std::move(value));
    };
    const bool sampled = profile.size > sampleSize;
    p.bytes = profile.size;
    add(L"Detected type", typeName(profile, language));
    add(L"Size", sizeLine(profile.size, language));
    if (profile.text.text() && !p.encoding.empty()) add(L"Encoding", p.encoding);
    if (!profile.size) return;
    // What the inspectors found comes as it is: their labels and values are translated and formatted already.
    if (const auto* report = reportOf(profile))
        for (const auto& block : report->blocks)
            for (const auto& field : block.fields) details.emplace_back(field.label, field.value);
    add(sampled ? L"Entropy (first 64 KiB)" : L"Entropy",
        std::format(L"{} {}", decimalText(profile.stats.entropy, 2, language), language.text(L"bits/byte")));
    add(L"Printable characters", percentText(profile.stats.printable, language));
}

Properties binaryProperties(const Document& doc, const Profile& profile) {
    const auto& language = doc.language;
    Properties p;
    if (!profile.size) {
        p.comment = language.text(L"Empty");
    } else if (reportOf(profile)) {
        p.comment = std::format(L"{} | {}", typeName(profile, language), sizeText(profile.size, language));
    } else {
        p.comment = std::format(L"{} | {} | {} {}", typeName(profile, language), sizeText(profile.size, language),
                                language.text(L"Entropy"), decimalText(profile.stats.entropy, 1, language));
    }
    describe(doc, profile, p);
    return p;
}

class DataDumpHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "DataDumpHandler"; }
    std::span<const std::string_view> extensions() const noexcept override {
        static constexpr std::string_view list[]{".dat", ".bin", ".exe", ".dll", ".sys", ".ocx",
                                                 ".scr", ".cpl", ".efi", ".drv", ".eot", ".eot_"};
        return list;
    }
    // Anything can be dumped, down to a single byte; what the file holds decides how it is shown.
    bool probe(std::string_view, Bytes) const override { return true; }
    bool range_read() const noexcept override { return true; }

    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        return guarded([&]() -> Result<Bitmap> {
            auto profile = profileOf(doc);
            if (!profile) return std::unexpected(profile.error());
            const Profile& p = **profile;
            if (p.text.text() && p.card) {
                if (auto bitmap = codeText().render_thumbnail(adopted(p.card, doc), side)) return bitmap;
            } else if (auto bitmap = pictureCard(doc, p, side)) {
                return std::move(*bitmap);
            }
            return hexCard(doc, p, side);
        });
    }
    Result<Bitmap> render_preview(const Document& doc, UINT side) const override {
        return guarded([&]() -> Result<Bitmap> {
            auto page = render_preview_page(doc, side, 0);
            if (!page) return std::unexpected(page.error());
            return std::move(page->bitmap);
        });
    }
    Result<PreviewPage> render_preview_page(const Document& doc, UINT side, size_t first) const override {
        return guarded([&]() -> Result<PreviewPage> {
            auto profile = profileOf(doc);
            if (!profile) return std::unexpected(profile.error());
            const Profile& p = **profile;
            if (p.text.text() && p.viewer) {
                if (auto page = codeText().render_preview_page(adopted(p.viewer, doc), side, first)) return page;
            }
            return hexPage(doc, p, pageOf(doc, side), first);
        });
    }
    Result<Properties> read_properties(const Document& doc) const override {
        return guarded([&]() -> Result<Properties> {
            auto profile = profileOf(doc);
            if (!profile) return std::unexpected(profile.error());
            const Profile& p = **profile;
            if (p.text.text() && p.viewer) {
                if (auto inner = codeText().read_properties(adopted(p.viewer, doc))) {
                    Properties result = std::move(*inner);
                    auto viewerDetails = std::move(result.details);
                    result.details.clear();
                    result.comment = std::format(L"{} | {}", typeName(p, doc.language), result.comment);
                    describe(doc, p, result);
                    for (auto& [key, value] : viewerDetails) result.details.emplace_back(std::move(key), std::move(value));
                    return result;
                }
            }
            return binaryProperties(doc, p);
        });
    }
};
}
const IFormatHandler& dataDump() { static DataDumpHandler h; return h; }
}
