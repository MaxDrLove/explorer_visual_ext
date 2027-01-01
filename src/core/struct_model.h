#pragma once
#include "struct_common.h"
#include "struct_json.h"

// A parsed structured document that renders itself. The handler builds one per Document (kept in Document::cache), so
// the thumbnail, the scrolling pages and the properties never parse the file twice.
namespace eve::structured {
class Model {
public:
    virtual ~Model() = default;
    // The renderers throw wil::ResultException or std::bad_alloc; the handler turns those into a Result.
    [[nodiscard]] virtual Bitmap thumbnail(const Document& doc, UINT side) = 0;
    [[nodiscard]] virtual PreviewPage page(const Document& doc, UINT side, size_t first) = 0;
    [[nodiscard]] virtual Properties properties(const Document& doc) = 0;
};
using ModelPtr = std::shared_ptr<Model>;

// JSON documents arrive fully loaded (the model keeps the buffer alive: cursors point into it); the XML ones are
// streamed from the document itself.
[[nodiscard]] Result<ModelPtr> openNotebook(Buffer text);
[[nodiscard]] Result<ModelPtr> openHar(Buffer text);
[[nodiscard]] Result<ModelPtr> openGeoJson(Buffer text);
[[nodiscard]] Result<ModelPtr> openGpx(const Document& doc);
[[nodiscard]] Result<ModelPtr> openKml(const Document& doc);

// Checks the whole text once and returns a cursor at the root value (or the reason it is unusable).
[[nodiscard]] Result<json::Value> parseJson(std::string_view text);
}
