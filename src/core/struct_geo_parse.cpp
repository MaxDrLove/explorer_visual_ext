#include "struct_geo.h"
#include "struct_model.h"
#include "struct_xml.h"
#include <charconv>
#include <chrono>

namespace eve::structured::geo {
namespace {
constexpr size_t kTextBytes = 2048;      // bytes of a name or description that are kept
constexpr size_t kTimes = 2'000'000;     // gx:Track times remembered
constexpr double kSeconds =
#ifdef NDEBUG
    3.0;
#else
    30.0;   // the debug build is several times slower and the tests feed it large files
#endif

bool blank(char c) noexcept { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

std::optional<double> numberOf(std::string_view s) {
    while (!s.empty() && blank(s.front())) s.remove_prefix(1);
    while (!s.empty() && blank(s.back())) s.remove_suffix(1);
    if (!s.empty() && s.front() == '+') s.remove_prefix(1);
    if (s.empty()) return std::nullopt;
    double v{};
    const auto [stop, error] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (error != std::errc{} || stop == s.data() || !std::isfinite(v)) return std::nullopt;
    return v;
}

// Text of a name: trimmed, inner white space folded to single spaces.
std::wstring nameOf(std::string_view raw, size_t maxChars) {
    std::string folded;
    bool space = true;
    for (const char c : raw) {
        if (blank(c)) {
            space = true;
            continue;
        }
        if (space && !folded.empty()) folded.push_back(' ');
        space = false;
        folded.push_back(c);
    }
    return tidyUtf8(folded, maxChars);
}

std::string_view attribute(std::span<const xml::Attribute> attributes, std::string_view name) {
    for (const auto& a : attributes)
        if (a.name == name) return a.value;
    return {};
}

class Deadline {
public:
    explicit Deadline(double seconds) : end_(std::chrono::steady_clock::now() + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(seconds))) {}
    [[nodiscard]] bool expired() { return (++calls_ & 1023) == 0 && std::chrono::steady_clock::now() > end_; }

private:
    std::chrono::steady_clock::time_point end_;
    size_t calls_ = 0;
};

// Collects the text of one element, bounded.
struct Text {
    std::string value;
    void add(std::string_view chunk) {
        if (value.size() < kTextBytes) value.append(chunk.substr(0, kTextBytes - value.size()));
    }
};

// ---- GPX -------------------------------------------------------------------------------------------------------
class GpxSink final : public xml::Sink {
public:
    explicit GpxSink(Builder& builder) : b_(builder) {}
    [[nodiscard]] bool sawRoot() const noexcept { return root_; }

    bool open(std::string_view qualified, std::span<const xml::Attribute> attributes) override {
        const auto name = xml::localName(qualified);
        const Role parent = roles_.empty() ? Role::none : roles_.back();
        Role role = Role::other;
        Capture capture = Capture::none;
        switch (parent) {
        case Role::none:
            if (name == "gpx") {
                role = Role::gpx;
                root_ = true;
                b_.data.creator = nameOf(attribute(attributes, "creator"), 120);
            }
            break;
        case Role::gpx:
        case Role::metadata:
            if (name == "name") capture = Capture::title;
            else if (name == "desc") capture = Capture::description;
            else if (name == "author") {
                role = Role::author;
                capture = Capture::author;   // GPX 1.0: the text itself; GPX 1.1: replaced by the <name> child
            } else if (parent == Role::gpx) {
                if (name == "metadata") role = Role::metadata;
                else if (name == "trk") {
                    role = Role::trk;
                    b_.beginFeature();
                    ++b_.data.counts.tracks;
                } else if (name == "rte") {
                    role = Role::rte;
                    b_.beginFeature();
                    ++b_.data.counts.routes;
                    b_.beginLine(Shape::route);
                } else if (name == "wpt") {
                    role = Role::wpt;
                    b_.beginFeature();
                    startPoint(attributes, false);
                }
            }
            break;
        case Role::author:
            if (name == "name") capture = Capture::author;
            break;
        case Role::trk:
            if (name == "name") capture = Capture::feature;
            else if (name == "trkseg") {
                role = Role::segment;
                ++b_.data.counts.segments;
                b_.beginLine(Shape::track);
            } else if (name == "trkpt") {
                role = Role::point;
                if (!b_.partOpen()) b_.beginLine(Shape::track);
                startPoint(attributes, true);
            }
            break;
        case Role::segment:
            if (name == "trkpt") {
                role = Role::point;
                startPoint(attributes, true);
            }
            break;
        case Role::rte:
            if (name == "name") capture = Capture::feature;
            else if (name == "rtept") {
                role = Role::point;
                startPoint(attributes, false);
            }
            break;
        case Role::wpt:
            if (name == "name") capture = Capture::feature;
            break;
        case Role::point:
            if (name == "ele") capture = Capture::elevation;
            else if (name == "time" && timed_) capture = Capture::time;
            break;
        default: break;
        }
        roles_.push_back(role);
        if (capture != Capture::none) {
            capture_ = capture;
            captureDepth_ = roles_.size();
            text_.value.clear();
        }
        return true;
    }

    void text(std::string_view chunk) override {
        if (capture_ != Capture::none) text_.add(chunk);
    }
    [[nodiscard]] bool wantsText() const override { return capture_ != Capture::none; }

    void close(std::string_view) override {
        if (roles_.empty()) return;
        if (capture_ != Capture::none && roles_.size() == captureDepth_) commit();
        switch (roles_.back()) {
        case Role::point: b_.vertex(lon_, lat_, ele_, time_); break;
        case Role::wpt:
            b_.point(Shape::waypoint, lon_, lat_);
            b_.endFeature();
            break;
        case Role::segment: b_.endPart(); break;
        case Role::trk:
        case Role::rte: b_.endFeature(); break;
        case Role::author:
            if (b_.data.author.empty() && !author_.empty()) b_.data.author = author_;
            break;
        default: break;
        }
        roles_.pop_back();
    }

private:
    enum class Role : uint8_t { none, other, gpx, metadata, author, trk, segment, rte, wpt, point };
    enum class Capture : uint8_t { none, title, description, feature, author, elevation, time };

    Builder& b_;
    std::vector<Role> roles_;
    Capture capture_ = Capture::none;
    size_t captureDepth_ = 0;
    Text text_;
    std::wstring author_;
    bool root_ = false;
    bool timed_ = false;   // only track points carry a travel time: the stamps of routes and waypoints are unrelated dates
    double lon_ = kNan, lat_ = kNan, ele_ = kNan, time_ = kNan;

    void startPoint(std::span<const xml::Attribute> attributes, bool timed) {
        lat_ = numberOf(attribute(attributes, "lat")).value_or(kNan);
        lon_ = numberOf(attribute(attributes, "lon")).value_or(kNan);
        ele_ = time_ = kNan;
        timed_ = timed;
    }
    void commit() {
        const std::string_view value = text_.value;
        switch (capture_) {
        case Capture::title:
            if (b_.data.title.empty()) b_.data.title = nameOf(value, 160);
            break;
        case Capture::description:
            if (b_.data.description.empty()) b_.data.description = nameOf(value, 400);
            break;
        case Capture::feature: b_.nameFeature(nameOf(value, 160)); break;
        case Capture::author: author_ = nameOf(value, 120); break;
        case Capture::elevation: ele_ = numberOf(value).value_or(kNan); break;
        case Capture::time: time_ = parseIso8601(std::string_view(value).substr(0, 64)).value_or(kNan); break;
        default: break;
        }
        capture_ = Capture::none;
    }
};

// ---- KML -------------------------------------------------------------------------------------------------------
class KmlSink final : public xml::Sink {
public:
    explicit KmlSink(Builder& builder) : b_(builder) {}
    [[nodiscard]] bool sawRoot() const noexcept { return root_; }

    bool open(std::string_view qualified, std::span<const xml::Attribute>) override {
        const auto name = xml::localName(qualified);
        const Role parent = roles_.empty() ? Role::none : roles_.back();
        Role role = Role::other;
        Capture capture = Capture::none;
        if (parent == Role::none) {
            if (name == "kml") {
                role = Role::container;
                root_ = true;
            }
        } else if (name == "Placemark") {
            role = Role::placemark;
            b_.beginFeature();
        } else if (name == "Document" || name == "Folder") role = Role::container;
        else if (name == "name" && (parent == Role::container || parent == Role::placemark)) capture = Capture::name;
        else if (name == "description" && parent == Role::container) capture = Capture::description;
        else if (name == "Point") geometry_ = Geometry::point;
        else if (name == "LineString") {
            geometry_ = Geometry::line;
            ++b_.data.counts.lines;
            b_.beginLine(Shape::line);
        } else if (name == "LinearRing") {
            geometry_ = Geometry::ring;
            b_.beginRing(inner_ > 0);
        } else if (name == "innerBoundaryIs") ++inner_;
        else if (name == "Track") {   // gx:Track
            geometry_ = Geometry::track;
            ++b_.data.counts.lines;
            b_.beginLine(Shape::line);
            times_.clear();
            coordIndex_ = 0;
        } else if (name == "when" && geometry_ == Geometry::track) capture = Capture::when;
        else if (name == "coord" && geometry_ == Geometry::track) capture = Capture::coord;
        else if (name == "coordinates" && (geometry_ == Geometry::point || geometry_ == Geometry::line || geometry_ == Geometry::ring)) {
            coordinates_ = true;
            fields_ = 0;
            token_ = 0;
            afterComma_ = pending_ = false;
        }
        roles_.push_back(role);
        if (capture != Capture::none) {
            capture_ = capture;
            captureDepth_ = roles_.size();
            text_.value.clear();
        }
        return true;
    }

    void text(std::string_view chunk) override {
        if (coordinates_) feed(chunk);
        else if (capture_ != Capture::none) text_.add(chunk);
    }
    [[nodiscard]] bool wantsText() const override { return coordinates_ || capture_ != Capture::none; }

    void close(std::string_view qualified) override {
        if (roles_.empty()) return;
        const auto name = xml::localName(qualified);
        if (capture_ != Capture::none && roles_.size() == captureDepth_) commit();
        if (name == "coordinates" && coordinates_) {
            endTuple();
            coordinates_ = false;
        } else if (name == "Placemark") b_.endFeature();
        else if (name == "Point") geometry_ = Geometry::none;
        else if (name == "LineString" || name == "LinearRing" || name == "Track") {
            b_.endPart();
            geometry_ = Geometry::none;
        } else if (name == "innerBoundaryIs" && inner_ > 0) --inner_;
        roles_.pop_back();
    }

private:
    enum class Role : uint8_t { none, other, container, placemark };
    enum class Capture : uint8_t { none, name, description, when, coord };
    enum class Geometry : uint8_t { none, point, line, ring, track };

    Builder& b_;
    std::vector<Role> roles_;
    Capture capture_ = Capture::none;
    Geometry geometry_ = Geometry::none;
    size_t captureDepth_ = 0, inner_ = 0, coordIndex_ = 0;
    Text text_;
    std::vector<double> times_;
    bool root_ = false, coordinates_ = false, afterComma_ = false, pending_ = false;
    double values_[3]{};
    size_t fields_ = 0;
    char number_[64]{};
    size_t token_ = 0;

    void commit() {
        const std::string_view value = text_.value;
        switch (capture_) {
        case Capture::name:
            if (!roles_.empty() && roles_.size() >= 2 && roles_[roles_.size() - 2] == Role::placemark) b_.nameFeature(nameOf(value, 160));
            else if (b_.data.title.empty()) b_.data.title = nameOf(value, 160);
            break;
        case Capture::description:
            if (b_.data.description.empty()) b_.data.description = nameOf(htmlToText(value, kTextBytes), 400);
            break;
        case Capture::when:
            if (times_.size() < kTimes) times_.push_back(parseIso8601(value.substr(0, 64)).value_or(kNan));
            break;
        case Capture::coord: {
            double v[3]{kNan, kNan, kNan};
            size_t n = 0, i = 0;
            const auto separator = [](char c) { return blank(c) || c == ','; };
            while (n < 3 && i < value.size()) {
                while (i < value.size() && separator(value[i])) ++i;
                const size_t from = i;
                while (i < value.size() && !separator(value[i])) ++i;
                if (i > from) v[n++] = numberOf(value.substr(from, i - from)).value_or(kNan);
            }
            const double time = coordIndex_ < times_.size() ? times_[coordIndex_] : kNan;
            ++coordIndex_;
            b_.vertex(v[0], v[1], v[2], time);
            break;
        }
        default: break;
        }
        capture_ = Capture::none;
    }

    // "lon,lat[,alt] lon,lat ...": a tuple ends at white space once it has two numbers, unless a comma follows.
    void feed(std::string_view chunk) {
        for (const char c : chunk) {
            if (c == ',') {
                pending_ = false;
                endNumber();
                afterComma_ = true;
            } else if (blank(c)) {
                endNumber();
                if (!afterComma_ && fields_ >= 2) pending_ = true;
            } else {
                if (pending_) endTuple();
                if (token_ < sizeof(number_)) number_[token_++] = c;
                afterComma_ = false;
            }
        }
    }
    void endNumber() {
        if (!token_) return;
        if (fields_ < 3) values_[fields_++] = numberOf(std::string_view(number_, token_)).value_or(kNan);
        token_ = 0;
    }
    void endTuple() {
        endNumber();
        pending_ = false;
        if (fields_ >= 2) {
            const double alt = fields_ >= 3 ? values_[2] : kNan;
            if (geometry_ == Geometry::point) b_.point(Shape::point, values_[0], values_[1]);
            else b_.vertex(values_[0], values_[1], alt);
        } else if (fields_) {
            b_.vertex(kNan, kNan);
        }
        fields_ = 0;
        afterComma_ = false;
    }
};

Result<std::shared_ptr<Data>> finishXml(Builder& builder, const xml::Outcome& outcome, bool root, const char* notThis) {
    if (outcome.end == xml::End::tooDeep) return fail("XML document is nested too deeply", E_INVALIDARG);
    if (!root) {
        if (outcome.end == xml::End::unreadable && !outcome.consumed) return fail("Short stream read");
        return fail(notThis);
    }
    auto data = builder.finish();
    data->truncated = outcome.end == xml::End::truncated || outcome.end == xml::End::unreadable;
    data->consumed = outcome.consumed;
    return data;
}

// ---- GeoJSON ---------------------------------------------------------------------------------------------------
class GeoJsonReader {
public:
    GeoJsonReader(Builder& builder) : b_(builder), deadline_(kSeconds) {}
    [[nodiscard]] bool read(json::Value root);
    [[nodiscard]] bool timedOut() const noexcept { return timedOut_; }

private:
    using Value = json::Value;
    Builder& b_;
    Deadline deadline_;
    bool timedOut_ = false;

    void bounds(Value v);
    void feature(Value f);
    void geometry(Value g, int depth);
    bool position(Value p, double& lon, double& lat, double& ele);
    void positions(Value list);
    void vertices(Value list);
};

constexpr int kGeometryDepth = 16;

void GeoJsonReader::bounds(Value v) {
    double w[6];
    size_t n = 0;
    v.elements([&](Value x) {
        if (n < 6) w[n++] = x.number().value_or(kNan);
    });
    if (n == 4) b_.declare(w[0], w[1], w[2], w[3]);
    else if (n == 6) b_.declare(w[0], w[1], w[3], w[4]);
}

bool GeoJsonReader::position(Value p, double& lon, double& lat, double& ele) {
    double v[3]{kNan, kNan, kNan};
    size_t n = 0;
    p.elements([&](Value x) {
        if (n < 3) v[n++] = x.number().value_or(kNan);
        return n < 3;
    });
    lon = v[0];
    lat = v[1];
    ele = v[2];
    return n >= 2;
}

void GeoJsonReader::vertices(Value list) {
    list.elements([&](Value p) {
        if (timedOut_ || (timedOut_ = deadline_.expired())) return false;
        double lon, lat, ele;
        if (position(p, lon, lat, ele)) b_.vertex(lon, lat, ele);
        else b_.vertex(kNan, kNan);
        return true;
    });
}

void GeoJsonReader::positions(Value list) {
    list.elements([&](Value p) {
        if (timedOut_ || (timedOut_ = deadline_.expired())) return false;
        double lon, lat, ele;
        if (position(p, lon, lat, ele)) b_.point(Shape::point, lon, lat);
        else b_.point(Shape::point, kNan, kNan);
        return true;
    });
}

void GeoJsonReader::geometry(Value g, int depth) {
    if (!g.isObject()) return;
    const auto type = g.member("type").raw();
    if (type == "GeometryCollection") {
        if (depth >= kGeometryDepth) return;
        g.member("geometries").elements([&](Value child) { geometry(child, depth + 1); return !timedOut_; });
        return;
    }
    const auto coordinates = g.member("coordinates");
    if (!coordinates.isArray()) return;
    const auto line = [&](Value list) {
        ++b_.data.counts.lines;
        b_.beginLine(Shape::line);
        vertices(list);
        b_.endPart();
    };
    const auto polygon = [&](Value rings) {
        bool outer = true;
        rings.elements([&](Value ring) {
            b_.beginRing(!outer);
            outer = false;
            vertices(ring);
            b_.endPart();
            return !timedOut_;
        });
    };
    if (type == "Point") {
        double lon, lat, ele;
        if (position(coordinates, lon, lat, ele)) b_.point(Shape::point, lon, lat);
        else b_.point(Shape::point, kNan, kNan);
    } else if (type == "MultiPoint") positions(coordinates);
    else if (type == "LineString") line(coordinates);
    else if (type == "MultiLineString") coordinates.elements([&](Value l) { line(l); return !timedOut_; });
    else if (type == "Polygon") polygon(coordinates);
    else if (type == "MultiPolygon") coordinates.elements([&](Value p) { polygon(p); return !timedOut_; });
}

void GeoJsonReader::feature(Value f) {
    b_.beginFeature();
    Value geometryValue;
    f.members([&](std::string_view key, Value v) {
        if (key == "geometry") geometryValue = v;
        else if (key == "properties" && v.isObject()) {
            int rank = 0;
            std::wstring best;
            v.members([&](std::string_view k, Value x) {
                const auto lower = lowered(k);
                const int r = lower == "name" ? 4 : lower == "title" ? 3 : lower == "label" ? 2 : 0;
                if (r <= rank || !(x.isString() || x.isNumber())) return;
                auto text = nameOf(x.isString() ? x.string(kTextBytes) : std::string(x.source().substr(0, 40)), 160);
                if (text.empty()) return;   // a blank name does not hide a title
                rank = r;
                best = std::move(text);
            });
            if (rank) b_.nameFeature(std::move(best));
        }
    });
    geometry(geometryValue, 0);
    b_.endFeature();
}

bool GeoJsonReader::read(Value root) {
    if (!root.isObject()) return false;
    const auto type = root.member("type").raw();
    if (type == "FeatureCollection") {
        Value features;
        root.members([&](std::string_view key, Value v) {
            if (key == "features") features = v;
            else if (key == "bbox") bounds(v);
            else if (key == "name" && v.isString()) b_.data.title = nameOf(v.string(kTextBytes), 160);
        });
        if (!features.isArray()) return false;
        features.elements([&](Value f) {
            if (f.isObject()) feature(f);
            return !timedOut_;
        });
        return true;
    }
    if (type == "Feature") {
        feature(root);
        return true;
    }
    for (const std::string_view known : {"Point", "MultiPoint", "LineString", "MultiLineString", "Polygon", "MultiPolygon", "GeometryCollection"})
        if (type == known) {
            b_.beginFeature();
            geometry(root, 0);
            b_.endFeature();
            if (const auto box = root.member("bbox"); box.isArray()) bounds(box);
            return true;
        }
    return false;
}
}

Result<std::shared_ptr<Data>> readGpx(const IByteStream& stream, const Budget& budget) {
    Builder builder(Format::gpx, budget);
    GpxSink sink(builder);
    xml::Limits limits;
    limits.seconds = kSeconds;
    const auto outcome = xml::scan(stream, sink, limits);
    return finishXml(builder, outcome, sink.sawRoot(), "Not a GPX document");
}

Result<std::shared_ptr<Data>> readKml(const IByteStream& stream, const Budget& budget) {
    Builder builder(Format::kml, budget);
    KmlSink sink(builder);
    xml::Limits limits;
    limits.seconds = kSeconds;
    const auto outcome = xml::scan(stream, sink, limits);
    return finishXml(builder, outcome, sink.sawRoot(), "Not a KML document");
}

Result<std::shared_ptr<Data>> readGeoJson(std::string_view text, const Budget& budget) {
    const auto root = parseJson(text);
    if (!root) return std::unexpected(root.error());
    Builder builder(Format::geoJson, budget);
    GeoJsonReader reader(builder);
    if (!reader.read(*root)) return fail("Not a GeoJSON document");
    auto data = builder.finish();
    data->truncated = reader.timedOut();
    data->consumed = text.size();
    return data;
}
}
