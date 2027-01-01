#pragma once
#include "raw_types.h"

namespace eve::raw {
// Recognises the container by its signature (the extension is not trusted). `b` is the start of the file.
Format detect(Bytes b);

// Metadata and not yet validated previews of any container; TIFF-structured files are handed to the TIFF walker.
void walkContainer(Format format, Source& src, Meta& meta, std::vector<Candidate>& found);
}
