#pragma once
#include "sheet_model.h"
#include "sheet_zip.h"

// Reads the parts of an OOXML workbook that the grid preview needs. Hostile files only ever shorten the result.
namespace eve::sheet {
// How much of the workbook a caller needs: metadata and sheet names, a few rows of the first sheet, or every visible
// sheet up to maxRows rows.
enum class Depth : uint8_t { properties, thumbnail, preview };
// Fails when the file is not a readable Open XML package. A password-protected workbook (an OLE container holding
// an EncryptedPackage stream) is not a failure: it comes back with `encrypted` set and no sheets.
[[nodiscard]] Result<std::shared_ptr<const Workbook>> readWorkbook(const Document& doc, Depth depth);
// The picture Excel stored in docProps/thumbnail.* (JPEG or PNG), decoded; an error when there is none.
[[nodiscard]] Result<wil::com_ptr<IWICBitmapSource>> embeddedThumbnail(const Document& doc);
}
