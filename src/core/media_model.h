#pragma once
#include "media.h"
#include "graphics.h"

namespace eve::media {
// What the media handler keeps of one document between renders (Document::cache).
struct Model {
    Facts facts;
    Bitmap picture{};        // the cover, or a frame of the video; empty when the file offers neither
    bool fromVideo{};        // `picture` is a video frame, so the page has a picture area
    bool probed{};           // Media Foundation has been asked (once per document)
    bool playable{};         // Windows can decode the file
    UINT width{}, height{};  // the picture size of a video
    Bitmap still{};          // the frame shown while the player is paused or finished
    std::shared_ptr<SharedStream> share;
};

// A page for the Preview pane: header, the picture or cover, the transport bar and the facts.
[[nodiscard]] Result<PreviewPage> drawPage(const Document& doc, const Model& model, UINT side);
// The thumbnail: the cover or a frame of the video (with a play mark), else nothing (the caller draws a type icon).
[[nodiscard]] Result<Bitmap> drawThumbnail(const Document& doc, const Model& model, UINT side);
// The label/value lines of the facts list, labels translated. The tags of a sound (title, artist, album, year, genre) are
// only listed when `withTags` is set: the page draws them beside the cover instead, while the property list and the copied
// text need them.
[[nodiscard]] std::vector<std::pair<std::wstring, std::wstring>> factRows(const Document& doc, const Model& model, bool withTags);
// "Title — Artist" for the header and the text copied with Ctrl+C.
[[nodiscard]] std::wstring headline(const Document& doc, const Model& model);
}
