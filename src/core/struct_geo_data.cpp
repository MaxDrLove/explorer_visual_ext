#include "struct_geo.h"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace eve::structured::geo {
namespace {
constexpr double kEarth = 6371008.8;   // mean radius in metres
constexpr double kGainStep = 2.0;      // elevation changes smaller than this (metres) are GPS noise
constexpr double kMaxElevation = 100000.0;

unsigned bitOf(Shape shape) noexcept {
    switch (shape) {
    case Shape::track: return 1;
    case Shape::route: return 2;
    case Shape::waypoint: return 4;
    case Shape::point: return 8;
    case Shape::line: return 16;
    case Shape::polygon: return 32;
    default: return 0;
    }
}
Shape shapeOf(unsigned mask) noexcept {
    if (!mask) return Shape::none;
    if (mask & (mask - 1)) return Shape::mixed;
    for (const auto shape : {Shape::track, Shape::route, Shape::waypoint, Shape::point, Shape::line, Shape::polygon})
        if (mask == bitOf(shape)) return shape;
    return Shape::mixed;
}
bool valid(double lon, double lat) noexcept {
    return std::isfinite(lon) && std::isfinite(lat) && lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0;
}
}

double haversine(double lon0, double lat0, double lon1, double lat1) noexcept {
    constexpr double rad = std::numbers::pi / 180.0;
    const double dp = (lat1 - lat0) * rad, dl = (lon1 - lon0) * rad;
    const double s = std::sin(dp / 2), t = std::sin(dl / 2);
    const double a = s * s + std::cos(lat0 * rad) * std::cos(lat1 * rad) * t * t;
    return 2.0 * kEarth * std::asin(std::min(1.0, std::sqrt(a)));
}

Builder::Builder(Format format, const Budget& budget) : budget_(budget) {
    data.format = format;
    std::fill(std::begin(binMin_), std::end(binMin_), std::numeric_limits<double>::infinity());
    std::fill(std::begin(binMax_), std::end(binMax_), -std::numeric_limits<double>::infinity());
}

void Builder::beginFeature(std::wstring name) {
    endFeature();
    featureOpen_ = true;
    name_ = std::move(name);
    mask_ = 0;
    featureVertices_ = 0;
    featureMeters_ = 0;
    feature_ = data.counts.features++;
}
void Builder::nameFeature(std::wstring name) {
    if (featureOpen_) name_ = std::move(name);
}
void Builder::endFeature() {
    if (!featureOpen_) return;
    closePart();
    featureOpen_ = false;
    if (feature_ < budget_.features) data.features.push_back({std::move(name_), shapeOf(mask_), featureVertices_, featureMeters_});
    name_.clear();
}

void Builder::beginLine(Shape shape) {
    if (!featureOpen_) beginFeature();
    closePart();
    mask_ |= bitOf(shape);
    partOpen_ = true;
    ring_ = false;
    hole_ = false;
    partSeen_ = 0;
    tailValid_ = false;
    hasPrevious_ = false;
    anchor_ = kNan;
    partFirst_ = partLast_ = kNan;
    partMeters_ = 0;
    partTimed_ = 0;
    storing_ = !full_ && data.parts.size() < budget_.parts;
    openBegin_ = data.vertices.size();
}
void Builder::beginRing(bool hole) {
    if (!featureOpen_) beginFeature();
    closePart();
    mask_ |= bitOf(Shape::polygon);
    partOpen_ = true;
    ring_ = true;
    hole_ = hole;
    partSeen_ = 0;
    tailValid_ = false;
    hasPrevious_ = false;
    storing_ = !full_ && data.parts.size() < budget_.parts;
    openBegin_ = data.vertices.size();
    if (!hole) ++data.counts.polygons;
}
void Builder::endPart() { closePart(); }

void Builder::closePart() {
    if (!partOpen_) return;
    if (tailValid_) {
        push(tail_);
        tailValid_ = false;
    }
    partOpen_ = false;
    if (!ring_ && partTimed_ >= 2 && partLast_ > partFirst_) {
        data.movingSeconds += partLast_ - partFirst_;
        data.timedMeters += partMeters_;
    }
    const size_t end = data.vertices.size();
    if (end > openBegin_)
        data.parts.push_back({static_cast<uint32_t>(std::min<size_t>(feature_, UINT32_MAX)), static_cast<uint32_t>(openBegin_), static_cast<uint32_t>(end), ring_, hole_});
}

void Builder::bin(double lon, double lat) {
    const int b = std::clamp(static_cast<int>(std::floor(lon + 180.0)), 0, 359);
    binned_[b] = true;
    binMin_[b] = std::min(binMin_[b], lon);
    binMax_[b] = std::max(binMax_[b], lon);
    latMin_ = std::min(latMin_, lat);
    latMax_ = std::max(latMax_, lat);
}

void Builder::vertex(double lon, double lat, double ele, double time) {
    if (!partOpen_) return;
    if (!valid(lon, lat)) {
        ++data.counts.invalid;
        return;
    }
    bin(lon, lat);
    ++data.counts.vertices;
    ++featureVertices_;
    const bool known = std::isfinite(ele) && std::fabs(ele) <= kMaxElevation;
    Vertex v{lon, lat, known ? static_cast<float>(ele) : std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN()};
    if (!ring_) {
        if (std::isfinite(time) && time >= 0) {   // before 1970 is a placeholder clock, not a date
            if (!std::isfinite(data.timeOrigin)) data.timeOrigin = time;
            v.t = static_cast<float>(time - data.timeOrigin);
            data.firstTime = std::isfinite(data.firstTime) ? std::min(data.firstTime, time) : time;
            data.lastTime = std::isfinite(data.lastTime) ? std::max(data.lastTime, time) : time;
            ++data.timedVertices;
            partFirst_ = std::isfinite(partFirst_) ? std::min(partFirst_, time) : time;
            partLast_ = std::isfinite(partLast_) ? std::max(partLast_, time) : time;
            ++partTimed_;
        } else {
            ++data.untimedVertices;
        }
        if (hasPrevious_) {
            const double d = haversine(previous_.lon, previous_.lat, lon, lat);
            data.meters += d;
            featureMeters_ += d;
            partMeters_ += d;
        }
        previous_ = v;
        hasPrevious_ = true;
        if (known) {
            data.minEle = std::isfinite(data.minEle) ? std::min(data.minEle, ele) : ele;
            data.maxEle = std::isfinite(data.maxEle) ? std::max(data.maxEle, ele) : ele;
            if (!std::isfinite(anchor_)) anchor_ = ele;
            else if (ele - anchor_ >= kGainStep) {
                data.gain += ele - anchor_;
                anchor_ = ele;
            } else if (anchor_ - ele >= kGainStep) {
                data.loss += anchor_ - ele;
                anchor_ = ele;
            }
        }
    }
    if (storing_) {
        if (partSeen_ % stride_ == 0) {
            push(v);
            tailValid_ = false;
        } else {
            tail_ = v;
            tailValid_ = true;
        }
    }
    ++partSeen_;
}

void Builder::point(Shape shape, double lon, double lat) {
    if (!featureOpen_) beginFeature();
    mask_ |= bitOf(shape);
    if (!valid(lon, lat)) {
        ++data.counts.invalid;
        return;
    }
    bin(lon, lat);
    ++featureVertices_;
    ++(shape == Shape::waypoint ? data.counts.waypoints : data.counts.points);
    if (data.points.size() < budget_.points)
        data.points.push_back({lon, lat, static_cast<uint32_t>(std::min<size_t>(feature_, UINT32_MAX))});
}

void Builder::push(const Vertex& v) {
    data.vertices.push_back(v);
    if (data.vertices.size() >= budget_.lineVertices) compact();
}

// Halves the kept vertices (every other one, and the last of each part) and doubles the stride new ones are kept at.
void Builder::compact() {
    size_t out = 0;
    const auto squeeze = [&](size_t begin, size_t end) {
        const size_t n = end - begin;
        for (size_t j = 0; j < n; ++j)
            if (j % 2 == 0 || j + 1 == n) data.vertices[out++] = data.vertices[begin + j];
    };
    for (auto& part : data.parts) {
        const size_t begin = part.begin, end = part.end;
        part.begin = static_cast<uint32_t>(out);
        squeeze(begin, end);
        part.end = static_cast<uint32_t>(out);
    }
    if (partOpen_) {
        const size_t begin = openBegin_, end = data.vertices.size();
        openBegin_ = out;
        squeeze(begin, end);
    }
    data.vertices.resize(out);
    stride_ *= 2;
    data.decimated = true;
    if (out >= budget_.lineVertices / 10 * 9) {   // nothing left to thin out: stop keeping more
        full_ = true;
        storing_ = false;
    }
}

void Builder::declare(double west, double south, double east, double north) {
    if (!valid(west, south) || !valid(east, north) || east < west || north < south) return;
    declared_ = true;
    declaredBounds_ = {west, south, east, north, true};
}

std::shared_ptr<Data> Builder::finish() {
    endFeature();
    int occupied = 0, first = -1;
    for (int i = 0; i < 360; ++i)
        if (binned_[i]) {
            ++occupied;
            if (first < 0) first = i;
        }
    if (occupied) {
        // The map starts right after the widest empty stretch of longitudes, so a track crossing the antimeridian stays whole.
        int gap = 0, start = 0, end = 359, last = 0;
        for (int i = 1; i <= 360; ++i) {
            const int at = (first + i) % 360;
            if (!binned_[at]) continue;
            if (i - last - 1 > gap) {
                gap = i - last - 1;
                start = at;
                end = (first + last) % 360;
            }
            last = i;
        }
        if (!gap) start = 0, end = 359;
        while (!binned_[start]) start = (start + 1) % 360;
        while (!binned_[end]) end = (end + 359) % 360;
        Bounds b{binMin_[start], latMin_, binMax_[end], latMax_, true};
        if (b.east < b.west) b.east += 360.0;
        data.bounds = b;
        data.origin = b.west;
    } else if (declared_) {
        data.bounds = declaredBounds_;
        data.origin = declaredBounds_.west;
    }
    if (data.hasTime()) data.gradient = Gradient::time;
    else if (data.hasElevation() && data.maxEle > data.minEle) data.gradient = Gradient::elevation;
    data.lineParts = static_cast<size_t>(std::ranges::count_if(data.parts, [](const Part& p) { return !p.ring; }));
    data.vertices.shrink_to_fit();
    return std::make_shared<Data>(std::move(data));
}
}
