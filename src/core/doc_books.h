#pragma once
#include "doc_common.h"

// Readers of the e-book / OpenDocument handler, one per format family. `*Probe` looks at the prefix only; `read*`
// parses the document and fails when the content is not what the extension claims.
namespace eve::doc {
[[nodiscard]] bool epubProbe(Bytes prefix);
[[nodiscard]] Result<Card> readEpub(const Document& doc);
[[nodiscard]] bool fb2Probe(Bytes prefix);
[[nodiscard]] Result<Card> readFb2(const Document& doc);
[[nodiscard]] bool mobiProbe(Bytes prefix);
[[nodiscard]] Result<Card> readMobi(const Document& doc);
[[nodiscard]] bool djvuProbe(Bytes prefix);
[[nodiscard]] Result<Card> readDjvu(const Document& doc);
[[nodiscard]] bool odfProbe(Bytes prefix);
[[nodiscard]] Result<Card> readOdf(const Document& doc);

// The content of an OpenDocument file for the Preview pane: text as a reading view, slides as an outline, sheets as a grid.
// Empty when the content cannot be shown, so that the caller keeps the metadata card.
[[nodiscard]] std::optional<Result<PreviewPage>> odfPage(const Document& doc, UINT side, size_t first);
[[nodiscard]] Result<std::wstring> odfPlainText(const Document& doc);

// Labels and notes are written in English and translated for the document's language.
[[nodiscard]] inline std::wstring tr(const Document& doc, std::wstring_view english) {
    return std::wstring(doc.language.text(english));
}
[[nodiscard]] inline std::wstring whole(uint64_t value) { return std::to_wstring(value); }
}
