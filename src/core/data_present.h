#pragma once
#include "card.h"
#include "data_clip.h"
#include "data_parquet.h"
#include "data_sqlite.h"
#include "data_view.h"

namespace eve::data {
// What the SQLite viewer shows for a parsed database: the body is laid out for `chars` characters per line.
[[nodiscard]] view::Report sqliteReport(const sqlite::Database& db, const Language& language, size_t chars);
[[nodiscard]] Properties sqliteProperties(const sqlite::Database& db, const Language& language);
// One table cell, styled by its SQLite storage class (shared with the Parquet viewer's NULL/number conventions).
[[nodiscard]] view::Cell sqliteCell(const sqlite::Value& value, const Language& language);

// The Parquet viewer: `rows` are the decoded first rows (null for the thumbnail and properties, which stay on the
// footer); `body` false stops after the title, chips and thumbnail rows.
[[nodiscard]] view::Report parquetReport(const parquet::Metadata& meta, const parquet::Rows* rows,
                                         const Language& language, size_t chars, bool body = true);
[[nodiscard]] Properties parquetProperties(const parquet::Metadata& meta, const Language& language);
// One value of a column, formatted by the column's physical and logical type.
[[nodiscard]] view::Cell parquetCell(const parquet::Element& element, const parquet::Value& value,
                                     const Language& language);

// The Clip Studio viewer (ENABLE_EXTRA_CODECS): the card around the preview picture, and the file properties.
[[nodiscard]] CardSpec clipCard(const clip::Info& info, const Language& language);
[[nodiscard]] Properties clipProperties(const clip::Info& info, const Language& language);
}
