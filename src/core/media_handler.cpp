#include "media_model.h"
#include "groups.h"
#include "tools.h"

// Audio and video files. The handler reads what the container says about the file (tags, duration, codecs, cover), asks
// Media Foundation for a poster frame and whether Windows can decode it, and draws the player page; the Preview pane
// owns the actual playback (see media::Player) and feeds its state back through Document::media.
namespace eve::media {
namespace {
constexpr UINT kCoverSide = 1024;

std::shared_ptr<Model> modelIn(const Document& doc) noexcept {
    return std::static_pointer_cast<Model>(doc.cache);
}

void decodeCover(Model& model) {
    if (model.facts.cover.empty()) return;
    auto decoded = decodeImage(model.facts.cover);
    if (decoded) {
        try {
            model.picture = scale(decoded->get(), kCoverSide);
        } catch (const wil::ResultException&) {
        }
    }
    Buffer().swap(model.facts.cover);
}

Result<std::shared_ptr<Model>> build(const Document& doc) try {
    if (auto cached = modelIn(doc)) return cached;
    if (!doc.stream) return fail("Missing stream", E_POINTER);
    auto facts = readFacts(*doc.stream, doc.extension);
    if (!facts) return std::unexpected(facts.error());
    auto model = std::make_shared<Model>();
    model->facts = std::move(*facts);
    decodeCover(*model);
    model->playable = !neverPlayable(model->facts, doc.extension);
    doc.media.playable = model->playable;
    doc.media.duration = model->facts.duration;
    doc.cache = model;
    return model;
} catch (const wil::ResultException& e) {
    return fail("Invalid or unsupported media file", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory", E_OUTOFMEMORY);
}

// Asks Media Foundation once per document. The shared stream made for it stays with the model, for the player.
void askWindows(const Document& doc, Model& model, bool wantPoster, double seconds) {
    if (model.probed) return;
    model.probed = true;
    if (neverPlayable(model.facts, doc.extension)) {
        model.playable = false;
    } else if (!available()) {
        model.playable = false;
    } else if (!model.facts.video) {
        // Sound has no picture to fetch, and Windows decides when Play is pressed whether it can decode the file: a
        // damaged tag can leave Media Foundation waiting on a file for seconds, and the pane must not wait with it.
        model.playable = true;
    } else if (auto share = shareOf(doc)) {
        auto found = probe(*share, L"media" + widen(doc.extension), wantPoster, .1, seconds);
        if (found.timedOut) {
            model.share.reset();       // cancelled: the player makes a new one
            model.playable = true;     // slow storage says nothing about the codecs
        } else {
            model.playable = found.opened;
            if (found.duration > 0 && model.facts.duration <= 0) model.facts.duration = found.duration;
            if (found.width && found.height) {
                model.width = found.width;
                model.height = found.height;
            }
            if (found.hasPoster) {
                model.picture = std::move(found.poster);
                model.fromVideo = true;
            }
        }
    }
    doc.media.playable = model.playable;
    if (model.facts.duration > 0) doc.media.duration = model.facts.duration;
}

class MediaHandler final : public IFormatHandler {
public:
    [[nodiscard]] std::string_view name() const noexcept override { return "MediaHandler"; }
    [[nodiscard]] std::span<const std::string_view> extensions() const noexcept override { return groups::mediaFile; }
    [[nodiscard]] bool probe(std::string_view ext, Bytes prefix) const override { return recognised(prefix, ext); }
    [[nodiscard]] bool range_read() const noexcept override { return true; }

    [[nodiscard]] Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        auto model = build(doc);
        if (!model) return std::unexpected(model.error());
        if ((*model)->facts.video && !(*model)->picture.bits) askWindows(doc, **model, true, 3.0);
        auto bitmap = drawThumbnail(doc, **model, side);
        if (bitmap) return bitmap;
        try {
            return typeIcon(iconLabel(doc.extension), iconColor(name(), doc.extension), side);
        } catch (const wil::ResultException& e) {
            return fail("Cannot draw the icon", e.GetErrorCode());
        }
    }
    [[nodiscard]] Result<Bitmap> render_preview(const Document& doc, UINT side) const override {
        auto page = render_preview_page(doc, side, 0);
        if (!page) return std::unexpected(page.error());
        return std::move(page->bitmap);
    }
    [[nodiscard]] Result<PreviewPage> render_preview_page(const Document& doc, UINT side, size_t) const override {
        auto model = build(doc);
        if (!model) return std::unexpected(model.error());
        askWindows(doc, **model, (*model)->facts.video, 4.0);
        return drawPage(doc, **model, side);
    }
    [[nodiscard]] Result<Properties> read_properties(const Document& doc) const override {
        auto model = build(doc);
        if (!model) return std::unexpected(model.error());
        const auto& facts = (*model)->facts;
        Properties out;
        out.comment = headline(doc, **model);
        out.width = facts.width ? facts.width : (*model)->width;
        out.height = facts.height ? facts.height : (*model)->height;
        out.channels = facts.channels;
        if (doc.stream) out.bytes = doc.stream->size();
        for (auto& row : factRows(doc, **model, true)) out.details.push_back(std::move(row));
        return out;
    }
    [[nodiscard]] Result<std::wstring> extract_text(const Document& doc) const override {
        auto model = build(doc);
        if (!model) return std::unexpected(model.error());
        std::wstring text = headline(doc, **model);
        for (const auto& [label, value] : factRows(doc, **model, true)) text += L"\r\n" + label + L": " + value;
        return text;
    }
};
}

const IFormatHandler& mediaHandler() {
    static const MediaHandler handler;
    return handler;
}

Result<std::shared_ptr<SharedStream>> shareOf(const Document& doc) try {
    auto model = modelIn(doc);
    if (!model) return fail("The media file has not been read", E_UNEXPECTED);
    if (model->share && !model->share->cancelled()) return model->share;
    const auto original = doc.stream ? doc.stream->rewind() : nullptr;
    if (!original) return fail("Missing stream", E_POINTER);
    auto created = SharedStream::create(original.get());
    if (!created) return std::unexpected(created.error());
    model->share = *created;
    return *created;
} catch (const wil::ResultException& e) {
    return fail("Cannot share the media stream", e.GetErrorCode());
}

bool hasVideo(const Document& doc) noexcept {
    const auto model = modelIn(doc);
    return model && (model->fromVideo || model->facts.video);
}

void keepStill(const Document& doc, Bitmap frame) noexcept {
    if (const auto model = modelIn(doc)) model->still = std::move(frame);
}
}

namespace eve {
const IFormatHandler& mediaFile() { return media::mediaHandler(); }
}
