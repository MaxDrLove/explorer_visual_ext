#pragma once
#include "doc_common.h"
#include "dom_builder.h"

// Word and PowerPoint packages (Office Open XML) turned into a rich::Tree, so that the rich viewer draws them.
namespace eve::office {
struct Meta {
    std::string title, author, modifiedBy, subject, keywords, description, created, modified, application, company;
    std::string pages, words, characters, slides;   // the counts Office stored in docProps/app.xml
};
struct Outcome {
    rich::Tree tree;
    Meta meta;
    wil::com_ptr<IWICBitmapSource> thumbnail;   // the picture Office saved in docProps/thumbnail.*, when there is one
    bool slides{};                              // a presentation, not a text document
    size_t images{};
};
// The kind of a package: true for Word, false for PowerPoint, an error for anything else.
[[nodiscard]] Result<bool> isWord(const doc::Package& package);
[[nodiscard]] Result<Outcome> readWord(const doc::Package& package);
[[nodiscard]] Result<Outcome> readSlides(const doc::Package& package, Language language);
[[nodiscard]] Meta readMeta(const doc::Package& package);
[[nodiscard]] wil::com_ptr<IWICBitmapSource> readThumbnail(const doc::Package& package);
// "data:image/png;base64,..." for a picture; empty when the type is not one the viewer decodes.
[[nodiscard]] std::wstring pictureUri(std::string_view name, Bytes bytes);

// One entry of a part's relationships file (word/_rels/document.xml.rels for word/document.xml).
struct Relation {
    std::string target;   // as written; resolve with doc::joinPath against the part
    bool external{};
    std::string type;     // the last segment of the relationship type: "image", "notesSlide", "hyperlink", ...
};
using Relations = std::unordered_map<std::string, Relation>;
[[nodiscard]] Relations relationsOf(const doc::Package& package, std::string_view part);
// The last value of an attribute: in "<p:sldId id="256" r:id="rId2"/>" the prefixes are dropped, so both are named "id".
[[nodiscard]] std::string_view lastAttr(const doc::Node& node, std::string_view local) noexcept;
}
