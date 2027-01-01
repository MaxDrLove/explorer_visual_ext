#pragma once
#include "archive_tree.h"
#include "card.h"

namespace eve::stream {
// The card drawn for a bzip2 or Zstandard file, as data: title, then the Format, Packed, Unpacked, Dictionary, Content
// and Note rows that apply, and for a text payload a blank row followed by its first lines. Tests read this instead
// of pixels.
[[nodiscard]] Result<CardSpec> streamCard(const Document& doc);
// The folder tree of a tar payload, or null when the payload is something else. Shares the single pass that the
// thumbnail, the preview and the properties use.
[[nodiscard]] Result<std::shared_ptr<const archive::Listing>> streamListing(const Document& doc);
}
