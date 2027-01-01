#include "data_present.h"
#include "groups.h"

// Owner: data agent. SQLite databases, Parquet tables and Clip Studio files, all read through ranged reads.
namespace eve {
namespace {
using namespace std::chrono_literals;

// What one document parsed into; kept in Document::cache so scrolling re-renders the page without re-reading.
struct Loaded {
    enum class Kind : uint8_t { sqlite, parquet, clip };
    bool glance{};      // thumbnail-level parse: no sample rows (Clip Studio: no preview picture)
    Kind kind{};        // which of the members below is filled
    data::sqlite::Database sqlite;
    data::parquet::Metadata meta;
    data::parquet::Rows rows;
#if ENABLE_EXTRA_CODECS
    data::clip::Info clip;
#endif
};

Result<std::shared_ptr<const Loaded>> load(const Document& doc, bool glance) try {
    if (doc.cache) {
        auto cached = std::static_pointer_cast<Loaded>(doc.cache);
        if (glance || !cached->glance) return cached;
    }
    if (!doc.stream) return fail("Missing stream", E_POINTER);
    auto loaded = std::make_shared<Loaded>();
    loaded->glance = glance;
    if (doc.extension == ".parquet") {
        auto meta = data::parquet::read(*doc.stream);
        if (!meta) return std::unexpected(meta.error());
        loaded->kind = Loaded::Kind::parquet;
        loaded->meta = std::move(*meta);
        if (!glance) loaded->rows = data::parquet::sample(*doc.stream, loaded->meta);
#if ENABLE_EXTRA_CODECS
    } else if (doc.extension == ".clip") {
        auto info = data::clip::read(*doc.stream, !glance);
        if (!info) return std::unexpected(info.error());
        loaded->kind = Loaded::Kind::clip;
        loaded->clip = std::move(*info);
#endif
    } else {
        data::sqlite::Options options;
        options.time = glance ? 150ms : 300ms;
        if (glance) options.sampleTables = 0;
        auto db = data::sqlite::read(*doc.stream, options);
        if (!db) return std::unexpected(db.error());
        loaded->sqlite = std::move(*db);
    }
    doc.cache = loaded;
    return loaded;
} catch (const std::bad_alloc&) {
    return fail("Data file is too complex", E_OUTOFMEMORY);
} catch (const wil::ResultException& e) {
    return fail("Cannot read the data file", e.GetErrorCode());
}

data::view::Report reportOf(const Loaded& l, const Document& doc, size_t chars, bool body) {
    return l.kind == Loaded::Kind::parquet
        ? data::parquetReport(l.meta, l.glance ? nullptr : &l.rows, doc.language, chars, body)
        : data::sqliteReport(l.sqlite, doc.language, chars);
}

class DataFileHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "DataFileHandler"; }
    bool range_read() const noexcept override { return true; }
    std::span<const std::string_view> extensions() const noexcept override {
        static const auto list = [] {
            std::vector<std::string_view> all(std::begin(groups::dataFile), std::end(groups::dataFile));
#if ENABLE_EXTRA_CODECS
            all.insert(all.end(), std::begin(groups::clipStudio), std::end(groups::clipStudio));
#endif
            return all;
        }();
        return list;
    }
    bool probe(std::string_view ext, Bytes prefix) const override {
#if ENABLE_EXTRA_CODECS
        if (ext == ".clip") return data::clip::probe(prefix);
#endif
        return ext == ".parquet" ? data::parquet::probe(prefix) : data::sqlite::probe(prefix);
    }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        // A Clip Studio thumbnail is its preview picture, so that one is read even for the thumbnail.
        auto loaded = load(doc, doc.extension != ".clip");
        if (!loaded) return std::unexpected(loaded.error());
#if ENABLE_EXTRA_CODECS
        if ((*loaded)->kind == Loaded::Kind::clip) return drawCard(doc, side, false, data::clipCard((*loaded)->clip, doc.language));
#endif
        return data::view::thumbnail(doc, reportOf(**loaded, doc, 0, false), side);
    }
    Result<Bitmap> render_preview(const Document& doc, UINT side) const override {
        auto page = render_preview_page(doc, side, 0);
        if (!page) return std::unexpected(page.error());
        return std::move(page->bitmap);
    }
    Result<PreviewPage> render_preview_page(const Document& doc, UINT side, size_t first) const override {
        auto loaded = load(doc, false);
        if (!loaded) return std::unexpected(loaded.error());
#if ENABLE_EXTRA_CODECS
        if ((*loaded)->kind == Loaded::Kind::clip) {
            auto bitmap = drawCard(doc, side, true, data::clipCard((*loaded)->clip, doc.language));
            if (!bitmap) return std::unexpected(bitmap.error());
            return PreviewPage{std::move(*bitmap)};
        }
#endif
        return data::view::page(doc, reportOf(**loaded, doc, data::view::charsPerLine(side, true), true), side, first);
    }
    Result<Properties> read_properties(const Document& doc) const override {
        auto loaded = load(doc, true);
        if (!loaded) return std::unexpected(loaded.error());
        const auto& l = **loaded;
#if ENABLE_EXTRA_CODECS
        if (l.kind == Loaded::Kind::clip) return data::clipProperties(l.clip, doc.language);
#endif
        return l.kind == Loaded::Kind::parquet ? data::parquetProperties(l.meta, doc.language)
                                               : data::sqliteProperties(l.sqlite, doc.language);
    }
};
}
const IFormatHandler& dataFile() { static DataFileHandler h; return h; }
}
