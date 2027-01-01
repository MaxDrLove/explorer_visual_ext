#include "cont_pdn.h"
#include "tools.h"

#if ENABLE_EXTRA_CODECS
namespace eve::cont {
namespace {
constexpr size_t maxXml = 4 * MiB, maxThumbnail = 3 * MiB;
}

Result<Info> readPdn(const Document& doc) {
    return guarded([&]() -> Result<Info> {
        if (!pdnProbe(doc.data)) raise("Corrupt Paint.NET file");
        const size_t length = number(doc.data, 4, 3, true);
        if (!length || length > maxXml) raise("Corrupt Paint.NET file");
        Ranged ranged(doc, 16 * MiB);
        const auto header = ranged.read(7, length);
        const auto xml = parseXml(header);
        const auto* root = xml.find(L"pdnImage");
        if (!root) raise("Corrupt Paint.NET file");
        const auto attribute = [&](std::wstring_view key) { return root->attribute(key); };
        const auto count = [&](std::wstring_view key, uint64_t limit) {
            const auto* text = attribute(key);
            return text ? whole(*text, limit) : std::nullopt;
        };
        Info info;
        info.title = L"Paint.NET";
        const auto width = count(L"width", 65535), height = count(L"height", 65535), layers = count(L"layers", 65535);
        if (width && height && *width && *height) {
            info.add(L"Image size", dimensions(*width, *height));
            info.width = static_cast<UINT>(*width);
            info.height = static_cast<UINT>(*height);
        }
        if (layers) info.add(L"Layers", std::to_wstring(*layers));
        if (const auto* saved = attribute(L"savedWithVersion"); saved && !saved->empty())
            info.add(L"Saved with", L"Paint.NET " + clean(*saved, 40));
        info.channels = 4;
        const auto* thumb = xml.find(L"thumb");
        const auto* png = thumb ? thumb->attribute(L"png") : nullptr;
        if (png && !png->empty()) {
            auto bytes = base64Decode(narrow(*png), maxThumbnail);
            if (bytes) {
                if (auto image = decodeImage(*bytes)) {
                    UINT w{}, h{};
                    (*image)->GetSize(&w, &h);
                    info.addMore(L"Thumbnail", dimensions(w, h));
                    if (!info.width) {
                        info.width = w;
                        info.height = h;
                    }
                    info.image = std::move(*image);
                }
            }
        }
        if (!info.image) info.add(L"Note", std::wstring(doc.language.text(L"Saved without a thumbnail")));
        return info;
    });
}
}
#endif
