#pragma once
#include "doc_common.h"
#include "dom_builder.h"
#include "sheet_model.h"

// The content of an OpenDocument file as something the Preview pane can draw: a reading view for text, a grid for
// spreadsheets and an outline for presentations. Drawings have no content to show, so they keep their card.
namespace eve::doc {
// "16.5cm", "2in", "12pt" -> CSS pixels; 0 for anything else.
[[nodiscard]] double odfPixels(std::string_view length) noexcept;
// content.xml of a text document (.odt .ott .odm) or presentation (.odp .otp) as a rich document.
[[nodiscard]] Result<rich::Tree> odfText(const Package& package, Language language);
[[nodiscard]] Result<rich::Tree> odfSlides(const Package& package, Language language);
// content.xml of a spreadsheet (.ods .ots) as the grid model the workbook preview draws; cells hold the text Calc shows.
[[nodiscard]] Result<std::shared_ptr<sheet::Workbook>> odfSheets(const Package& package);
}
