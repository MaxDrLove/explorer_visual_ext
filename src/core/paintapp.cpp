#include "cont_affinity.h"
#include "cont_cdr.h"
#include "cont_pdn.h"
#include "cont_xcf.h"
#include "groups.h"

// Owner: containers agent. Paint.NET, Affinity, CorelDRAW and GIMP files: the preview they embed or a composite of
// their layers, plus the file's facts.
#if ENABLE_EXTRA_CODECS
namespace eve {
namespace {
using namespace cont;

Result<Info> load(const Document& doc) {
    if (doc.extension == ".pdn") return readPdn(doc);
    if (doc.extension == ".cdr") return readCdr(doc);
    if (doc.extension == ".xcf") return readXcf(doc);
    return readAffinity(doc);
}

class PaintAppHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "PaintAppHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override { return groups::paintApp; }
    bool probe(std::string_view ext, Bytes prefix) const override {
        if (ext == ".pdn") return pdnProbe(prefix);
        if (ext == ".cdr") return cdrProbe(prefix);
        if (ext == ".xcf") return xcfProbe(prefix);
        return (ext == ".afphoto" || ext == ".afdesign" || ext == ".afpub") && affinityProbe(prefix);
    }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override { return draw(doc, side, false); }
    Result<Bitmap> render_preview(const Document& doc, UINT side) const override { return draw(doc, side, true); }
    Result<Properties> read_properties(const Document& doc) const override {
        auto info = cached<Info>(doc, [&] { return load(doc); });
        if (!info) return std::unexpected(info.error());
        return properties(doc, **info);
    }

    static Result<Bitmap> draw(const Document& doc, UINT side, bool preview) {
        auto info = cached<Info>(doc, [&] { return load(doc); });
        if (!info) return std::unexpected(info.error());
        return render(doc, side, preview, **info, (*info)->image);
    }
};
}
const IFormatHandler& paintApp() { static PaintAppHandler h; return h; }
}
#endif
