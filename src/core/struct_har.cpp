#include "struct_har.h"
#include "struct_flow.h"
#include "struct_model.h"
#include <algorithm>
#include <charconv>
#include <format>

namespace eve::structured {
namespace har {
Frame frameFor(UINT side) {
    Frame f;
    f.side = side;
    const auto edge = static_cast<float>(side);
    f.font = std::clamp(std::round(edge / 38.f), 10.f, 19.f);
    f.step = std::round(f.font * 1.42f);
    f.margin = std::round(f.font * .6f);
    f.head = std::round(f.step * 1.8f);
    f.width = std::max(20.f, edge - f.margin * 2 - 6.f);
    float y = f.head + std::round(f.margin * .6f);
    if (side >= 240) {
        f.tilesTop = y;
        f.tilesBottom = y + std::round(f.step * 2.3f);
        y = f.tilesBottom + std::round(f.margin * .7f);
    }
    f.tableTop = y;
    f.rowsTop = y + f.step + 2;
    f.capacity = std::max<size_t>(1, static_cast<size_t>(std::max(0.f, edge - f.rowsTop) / f.step));

    // The URL takes what the other columns leave; optional columns are added in order of importance while the URL
    // keeps about a third of the width.
    const float gap = std::round(f.font * .45f), minimum = f.width * .34f;
    f.status = {0, std::min(std::round(f.font * 2.8f), std::round(f.width * .45f)), true};
    float url = f.width - f.status.w - gap;
    const std::pair<Frame::Column*, float> optional[]{{&f.method, std::round(f.font * 3.7f)},
                                                      {&f.time, std::round(f.font * 3.6f)},
                                                      {&f.wave, std::clamp(std::round(f.width * .17f), f.font * 3.5f, f.font * 12.f)},
                                                      {&f.size, std::round(f.font * 4.1f)},
                                                      {&f.type, std::round(f.font * 2.8f)}};
    for (const auto& [column, w] : optional) {
        if (url - w - gap < minimum) continue;
        *column = {0, w, true};
        url -= w + gap;
    }
    f.url = {0, std::max(url, 8.f), true};
    float x = f.margin;
    for (auto* column : {&f.method, &f.status, &f.url, &f.type, &f.size, &f.time, &f.wave}) {
        if (!column->shown) continue;
        column->x = x;
        x += column->w + gap;
    }
    return f;
}

UINT statusColor(int status, const Palette& palette) {
    switch (status / 100) {
    case 1: return palette.neutral;
    case 2: return palette.ok;
    case 3: return palette.info;
    case 4: return palette.warn;
    default: return palette.bad;
    }
}
std::wstring statusLabel(int status) { return status <= 0 ? L"ERR" : std::to_wstring(status); }

ShownUrl shownUrl(std::string_view raw) {
    auto text = tidyUtf8(raw, kUrlChars);
    if (text.starts_with(L"data:") || text.starts_with(L"blob:")) return {clip(text, 64), 0};
    size_t from = 0;
    const auto scheme = text.find(L"://");
    if (scheme != std::wstring::npos && scheme < 12) {
        from = scheme + 3;
        if (scheme == 5 && _wcsnicmp(text.c_str(), L"https", 5) == 0) {
            text.erase(0, 8);
            from = 0;
        }
    } else {
        return {std::move(text), 0};
    }
    const auto stop = text.find_first_of(L"/?#", from);
    return {text, stop == std::wstring::npos ? text.size() : stop};
}
}

namespace {
using json::Value;

constexpr size_t kMaxEntries = 200000;
constexpr double kMaxMs = 3.2e10;   // about a year: nothing longer is a request
constexpr UINT kBlue = 0x1f6fd0;    // the band of the card

enum class Type : uint8_t { other, html, js, css, image, font, json, xml, text, media, wasm, xhr };

std::wstring_view typeName(Type type) {
    switch (type) {
    case Type::html: return L"html";
    case Type::js: return L"js";
    case Type::css: return L"css";
    case Type::image: return L"img";
    case Type::font: return L"font";
    case Type::json: return L"json";
    case Type::xml: return L"xml";
    case Type::text: return L"text";
    case Type::media: return L"media";
    case Type::wasm: return L"wasm";
    case Type::xhr: return L"xhr";
    default: return L"other";
    }
}

// `mime` is lower case without parameters.
Type classify(std::string_view mime, std::string_view resource) {
    const auto has = [&](std::string_view part) { return mime.find(part) != mime.npos; };
    if (mime.starts_with("text/html") || mime.starts_with("application/xhtml")) return Type::html;
    if (has("javascript") || has("ecmascript") || mime == "text/jscript") return Type::js;
    if (mime == "text/css") return Type::css;
    if (mime.starts_with("image/")) return Type::image;
    if (mime.starts_with("font/") || has("font")) return Type::font;
    if (has("json")) return Type::json;
    if (mime == "application/wasm") return Type::wasm;
    if (mime.starts_with("video/") || mime.starts_with("audio/") || has("mpegurl") || has("dash+xml")) return Type::media;
    if (has("xml")) return Type::xml;
    if (mime.starts_with("text/")) return Type::text;
    if (resource == "xhr" || resource == "fetch") return Type::xhr;
    if (resource == "document") return Type::html;
    if (resource == "stylesheet") return Type::css;
    if (resource == "script") return Type::js;
    if (resource == "image") return Type::image;
    if (resource == "font") return Type::font;
    if (resource == "media") return Type::media;
    return Type::other;
}

// Numbers, and numbers written as strings ("200"); never NaN or infinite.
std::optional<double> numberOf(Value v) {
    std::optional<double> out;
    if (v.isNumber()) out = v.number();
    else if (v.isString()) {
        const auto text = v.string(40);
        double parsed{};
        const auto [stop, error] = std::from_chars(text.data(), text.data() + text.size(), parsed);
        if (error == std::errc{} && stop != text.data()) out = parsed;
    }
    if (out && !std::isfinite(*out)) out.reset();
    return out;
}
double positive(double v) { return std::isfinite(v) && v > 0 ? std::min(v, kMaxMs) : 0.0; }

std::wstring nameAndVersion(Value v) {
    if (!v.isObject()) return {};
    std::string name, version;
    v.members([&](std::string_view key, Value x) {
        if (key == "name" && x.isString()) name = x.string(80);
        else if (key == "version" && x.isString()) version = x.string(40);
    });
    auto text = tidyUtf8(name, 80);
    if (!version.empty()) text += (text.empty() ? L"" : L" ") + tidyUtf8(version, 40);
    return text;
}

// "Text/HTML; charset=UTF-8" -> "text/html"
std::string mimeOf(std::string_view raw) {
    auto mime = lowered(raw.substr(0, raw.find(';')));
    const auto first = mime.find_first_not_of(" \t");
    if (first == std::string::npos) return {};
    mime.erase(0, first);
    mime.erase(mime.find_last_not_of(" \t") + 1);
    return mime;
}

struct Entry {
    double start = kNan;   // epoch milliseconds
    float wait = 0, receive = 0;   // milliseconds up to the first byte, then the download
    int64_t size = -1;             // bytes on the wire; -1 = unknown
    uint32_t at = 0;               // Har::pool_: the method, then the URL as shown
    uint16_t status = 0;
    uint8_t methodLength = 0, urlLength = 0, hostEnd = 0;
    Type type = Type::other;
};

class Har final : public Model {
public:
    [[nodiscard]] bool parse(Value root);
    Bitmap thumbnail(const Document& doc, UINT side) override;
    PreviewPage page(const Document& doc, UINT side, size_t first) override;
    Properties properties(const Document& doc) override;

private:
    std::vector<Entry> entries_;
    std::wstring pool_;
    size_t total_ = 0, errors_ = 0, pages_ = 0;
    uint64_t transferred_ = 0;
    double minStart_ = kNan, maxEnd_ = kNan, longest_ = 0;
    std::string version_;
    std::wstring browser_, creator_, firstPage_;

    void readEntry(Value e);
    [[nodiscard]] double span() const;
    [[nodiscard]] double offsetOf(const Entry& e) const { return std::isfinite(e.start) && std::isfinite(minStart_) ? std::max(0.0, e.start - minStart_) : 0.0; }
    [[nodiscard]] std::wstring_view method(const Entry& e) const { return std::wstring_view(pool_).substr(e.at, e.methodLength); }
    [[nodiscard]] std::wstring_view url(const Entry& e) const { return std::wstring_view(pool_).substr(e.at + e.methodLength, e.urlLength); }
    [[nodiscard]] std::wstring title(const Document& doc) const { return firstPage_.empty() ? std::wstring(doc.language.text(L"HTTP Archive")) : firstPage_; }
    [[nodiscard]] const std::wstring& software() const { return browser_.empty() ? creator_ : browser_; }
    void header(Painter& p, const har::Frame& f, const Document& doc) const;
    void tiles(Painter& p, const har::Frame& f, const Document& doc) const;
    void columns(Painter& p, const har::Frame& f, const Document& doc) const;
    void row(Painter& p, const har::Frame& f, const Entry& e, size_t index, float y, const Document& doc, double total) const;
    Bitmap card(const Document& doc, UINT side) const;
};

void Har::readEntry(Value e) {
    Entry entry;
    std::string verb, address, mime, resource;
    double time = -1, blocked = -1, dns = -1, connect = -1, send = -1, waiting = -1, receiving = -1;
    double transfer = -1, bodySize = -1, headersSize = -1, contentSize = -1, status = 0;
    e.members([&](std::string_view key, Value v) {
        if (key == "startedDateTime") {
            if (v.isString())
                if (const auto t = parseIso8601(v.string(64))) entry.start = *t * 1000.0;
        } else if (key == "time") time = numberOf(v).value_or(-1);
        else if (key == "request") {
            v.members([&](std::string_view k, Value x) {
                if (k == "method") verb = x.string(24);
                else if (k == "url") address = x.string(har::kUrlChars * 4 + 16);
            });
        } else if (key == "response") {
            v.members([&](std::string_view k, Value x) {
                if (k == "status") status = numberOf(x).value_or(0);
                else if (k == "bodySize") bodySize = numberOf(x).value_or(-1);
                else if (k == "headersSize") headersSize = numberOf(x).value_or(-1);
                else if (k == "_transferSize") transfer = numberOf(x).value_or(-1);
                else if (k == "content")
                    x.members([&](std::string_view c, Value y) {
                        if (c == "size") contentSize = numberOf(y).value_or(-1);
                        else if (c == "mimeType") mime = mimeOf(y.string(120));
                    });
            });
        } else if (key == "timings") {
            v.members([&](std::string_view k, Value x) {
                const double n = numberOf(x).value_or(-1);
                if (k == "blocked") blocked = n;
                else if (k == "dns") dns = n;
                else if (k == "connect") connect = n;
                else if (k == "send") send = n;
                else if (k == "wait") waiting = n;
                else if (k == "receive") receiving = n;
            });
        } else if (key == "_resourceType") resource = lowered(v.string(24));
    });

    // `time` is the whole request; without it the phases add up (ssl is already part of connect).
    const double phases = positive(blocked) + positive(dns) + positive(connect) + positive(send) + positive(waiting) + positive(receiving);
    const double total = std::isfinite(time) && time >= 0 ? std::min(time, kMaxMs) : std::min(phases, kMaxMs);
    const double tail = std::min(positive(receiving), total);
    entry.wait = static_cast<float>(total - tail);
    entry.receive = static_cast<float>(tail);
    entry.status = static_cast<uint16_t>(std::isfinite(status) ? std::clamp(std::floor(status), 0.0, 999.0) : 0.0);
    if (transfer >= 0) entry.size = static_cast<int64_t>(std::min(transfer, 1e15));
    else if (bodySize >= 0) entry.size = static_cast<int64_t>(std::min(bodySize, 1e15) + std::clamp(headersSize, 0.0, 1e9));
    else if (contentSize >= 0) entry.size = static_cast<int64_t>(std::min(contentSize, 1e15));
    entry.type = classify(mime, resource);

    ++total_;
    if (entry.size > 0) transferred_ = std::min<uint64_t>(transferred_ + static_cast<uint64_t>(entry.size), uint64_t{1} << 62);
    if (entry.status == 0 || entry.status >= 400) ++errors_;
    longest_ = std::max(longest_, total);
    if (std::isfinite(entry.start)) {
        minStart_ = std::isfinite(minStart_) ? std::min(minStart_, entry.start) : entry.start;
        maxEnd_ = std::isfinite(maxEnd_) ? std::max(maxEnd_, entry.start + total) : entry.start + total;
    }
    if (entries_.size() >= kMaxEntries) return;

    auto name = tidyUtf8(verb, 12);
    for (auto& c : name)
        if (c >= L'a' && c <= L'z') c = static_cast<wchar_t>(c - 32);
    const auto [shown, hostEnd] = har::shownUrl(address);
    entry.at = static_cast<uint32_t>(pool_.size());
    entry.methodLength = static_cast<uint8_t>(name.size());
    entry.urlLength = static_cast<uint8_t>(shown.size());
    entry.hostEnd = static_cast<uint8_t>(hostEnd);
    pool_ += name;
    pool_ += shown;
    entries_.push_back(entry);
}

bool Har::parse(Value root) {
    const auto log = root.member("log");
    if (!log.isObject()) return false;
    Value entries, pages, creator, browser;
    log.members([&](std::string_view key, Value v) {
        if (key == "version") {
            if (v.isString()) version_ = v.string(24);
            else if (v.isNumber()) version_ = std::string(v.source().substr(0, 12));
        } else if (key == "creator") creator = v;
        else if (key == "browser") browser = v;
        else if (key == "pages") pages = v;
        else if (key == "entries") entries = v;
    });
    if (!entries.isArray()) return false;
    creator_ = nameAndVersion(creator);
    browser_ = nameAndVersion(browser);
    pages.elements([&](Value page) {
        if (++pages_ == 1 && page.isObject()) firstPage_ = tidyUtf8(page.member("title").string(400), 120);
    });
    entries.elements([&](Value e) {
        if (e.isObject()) readEntry(e);
    });
    return true;
}

double Har::span() const {
    const double known = std::isfinite(minStart_) && std::isfinite(maxEnd_) ? maxEnd_ - minStart_ : 0.0;
    return std::max({known, longest_, 0.0});
}

// ---- drawing ---------------------------------------------------------------------------------------------------
void Har::header(Painter& p, const har::Frame& f, const Document& doc) const {
    const auto& pal = p.pal;
    const auto side = static_cast<float>(f.side);
    p.fill(0, 0, side, f.head, pal.band);
    // A waterfall for a logo.
    const float glyph = f.head * .5f, gx = f.margin, gy = (f.head - glyph) / 2, bar = glyph * .24f;
    const struct { float from, to; UINT rgb; } bars[]{{0.f, .62f, pal.ok}, {.22f, .86f, pal.info}, {.48f, 1.f, pal.warn}};
    for (size_t i = 0; i < 3; ++i)
        p.rounded(gx + glyph * bars[i].from, gy + static_cast<float>(i) * glyph * .38f, gx + glyph * bars[i].to,
                  gy + static_cast<float>(i) * glyph * .38f + bar, bar / 2, bars[i].rgb);
    const float x = gx + glyph + f.margin * .8f, size = f.font * 1.1f;
    auto right = countNoun(total_, doc.language, L"request", L"requests");
    if (!software().empty()) right = software() + L"  \u00b7  " + right;
    const float rightWidth = std::min(Painter::proportional(right, f.font * .9f) + 4, (side - x) * .5f);
    p.text(title(doc), x, (f.head - size * 1.36f) / 2, side - x - rightWidth - f.margin * 2, f.head, pal.text, Align::left, size, true);
    p.text(right, side - f.margin - rightWidth, (f.head - f.font * .9f * 1.36f) / 2, rightWidth, f.head, pal.faint, Align::right, f.font * .9f, false);
}

void Har::tiles(Painter& p, const har::Frame& f, const Document& doc) const {
    if (f.tilesBottom <= f.tilesTop) return;
    const auto& pal = p.pal;
    const auto& lang = doc.language;
    const std::pair<std::wstring, std::wstring_view> values[]{
        {countText(total_, lang), lang.text(L"Requests")},
        {sizeText(transferred_, lang), lang.text(L"Transferred")},
        {millisText(span(), lang), lang.text(L"Time span")},
        {countText(errors_, lang), lang.text(L"Errors")}};
    const float gap = f.margin * .7f, w = (f.width - gap * 3) / 4, h = f.tilesBottom - f.tilesTop;
    for (size_t i = 0; i < 4; ++i) {
        const float x = f.margin + static_cast<float>(i) * (w + gap);
        p.rounded(x, f.tilesTop, x + w, f.tilesBottom, 4, pal.panel);
        const UINT ink = i == 3 ? (errors_ ? pal.bad : pal.ok) : pal.text;
        const float size = f.font * 1.22f;
        p.text(values[i].first, x + f.margin * .8f, f.tilesTop + h * .08f, w - f.margin * 1.4f, h, ink, Align::left, size, true);
        p.text(values[i].second, x + f.margin * .8f, f.tilesTop + h * .08f + size * 1.4f, w - f.margin * 1.4f, h, pal.faint, Align::left, f.font * .78f);
    }
}

void Har::columns(Painter& p, const har::Frame& f, const Document& doc) const {
    const auto& pal = p.pal;
    const float size = f.font * .78f, y = f.tableTop + (f.step - size * 1.36f) / 2;
    const auto label = [&](const har::Frame::Column& c, std::wstring_view text, Align align) {
        if (c.shown) p.text(doc.language.text(text), c.x, y, c.w, f.step, pal.faint, align, size, true);
    };
    label(f.method, L"Method", Align::left);
    label(f.status, L"Status", Align::center);
    label(f.url, L"URL", Align::left);
    label(f.type, L"Type", Align::left);
    label(f.size, L"Size", Align::right);
    label(f.time, L"Time", Align::right);
    label(f.wave, L"Waterfall", Align::left);
    p.line(f.margin, f.rowsTop - 1, static_cast<float>(f.side) - f.margin, f.rowsTop - 1, pal.rule);
}

void Har::row(Painter& p, const har::Frame& f, const Entry& e, size_t index, float y, const Document& doc, double total) const {
    const auto& pal = p.pal;
    const auto side = static_cast<float>(f.side);
    if (index % 2) p.fill(f.margin * .5f, y, side - f.margin * .5f - 6, y + f.step, pal.panel, .5f);
    const float chipHeight = std::round(f.step * .74f), chipY = y + (f.step - chipHeight) / 2;
    const float size = f.font * .76f, textSize = f.font * .92f, textY = y + (f.step - textSize * 1.36f) / 2;
    const auto chip = [&](const har::Frame::Column& c, std::wstring_view label, UINT background, UINT foreground) {
        p.rounded(c.x, chipY, c.x + c.w, chipY + chipHeight, chipHeight * .28f, background);
        p.text(label, c.x, chipY + (chipHeight - size * 1.36f) / 2, c.w, chipHeight, foreground, Align::center, size, true, true);
    };
    if (f.method.shown) {
        const auto name = method(e);
        const bool writes = name != L"GET" && name != L"HEAD" && name != L"OPTIONS";
        chip(f.method, name, blend(pal.background, writes ? pal.warn : pal.accent, .2), pal.text);
    }
    const int status = e.status;
    chip(f.status, har::statusLabel(status), har::statusColor(status, pal), 0xffffff);

    const auto text = url(e);
    const auto host = text.substr(0, e.hostEnd), path = text.substr(e.hostEnd);
    float x = f.url.x;
    if (!host.empty()) {
        p.text(host, x, textY, f.url.w, f.step, e.hostEnd == text.size() ? pal.text : pal.faint, Align::left, textSize, false);
        x += std::min(Painter::proportional(host, textSize), f.url.w);
    }
    if (!path.empty() && x < f.url.x + f.url.w - 3) p.text(path, x, textY, f.url.x + f.url.w - x, f.step, pal.text, Align::left, textSize, false);

    if (f.type.shown) p.text(typeName(e.type), f.type.x, textY, f.type.w, f.step, pal.faint, Align::left, textSize * .92f, false);
    if (f.size.shown) {
        const auto label = e.size < 0 ? std::wstring(L"\u2013") : sizeText(static_cast<uint64_t>(e.size), doc.language);
        p.text(label, f.size.x, textY, f.size.w, f.step, pal.text, Align::right, textSize * .92f, false);
    }
    if (f.time.shown) p.text(millisText(static_cast<double>(e.wait) + e.receive, doc.language), f.time.x, textY, f.time.w, f.step, pal.text, Align::right, textSize * .92f, false);

    if (f.wave.shown) {
        const auto& c = f.wave;
        const float barHeight = std::max(3.f, std::round(f.step * .32f)), barY = y + (f.step - barHeight) / 2;
        const float right = c.x + c.w;
        const float from = std::min(c.x + c.w * static_cast<float>(offsetOf(e) / total), right - 2.f);
        const float full = std::max(2.f, c.w * static_cast<float>((static_cast<double>(e.wait) + e.receive) / total));
        const float to = std::min(right, from + full), split = std::min(to, from + c.w * static_cast<float>(e.wait / total));
        const bool problem = status == 0 || status >= 400;
        const UINT waiting = problem ? har::statusColor(status, pal) : pal.ok, receiving = problem ? waiting : pal.info;
        p.fill(from, barY, to, barY + barHeight, waiting, problem ? 1.f : .7f);
        if (split < to && e.receive > 0) p.fill(split, barY, to, barY + barHeight, receiving);
    }
}

PreviewPage Har::page(const Document& doc, UINT side, size_t first) {
    const auto f = har::frameFor(side);
    const size_t hidden = total_ - std::min(total_, entries_.size());
    const size_t count = entries_.size() + (hidden ? 1 : 0);
    const size_t base = std::min(first, count > f.capacity ? count - f.capacity : 0);
    const size_t visible = std::min(f.capacity, count - base);
    Canvas canvas(side);
    Painter p(canvas, f.font, lightTheme(), doc.language);
    const auto& pal = p.pal;
    p.fill(0, 0, static_cast<float>(side), static_cast<float>(side), pal.background);
    header(p, f, doc);
    tiles(p, f, doc);
    columns(p, f, doc);
    const double whole = std::max(1.0, span());
    for (size_t k = 0; k < visible; ++k) {
        const size_t index = base + k;
        const float y = f.rowsTop + static_cast<float>(k) * f.step;
        if (index < entries_.size()) row(p, f, entries_[index], index, y, doc, whole);
        else p.text(std::format(L"\u2026 {} {}", countText(hidden, doc.language), doc.language.text(L"more items")), f.margin, y + (f.step - f.font * 1.36f) / 2, f.width, f.step, pal.faint);
    }
    if (entries_.empty())
        p.text(doc.language.text(L"No requests"), f.margin, f.rowsTop + f.step * .3f, f.width, f.step, pal.faint, Align::left, f.font, false);
    flow::Layout scroll;
    scroll.side = side;
    scroll.top = f.rowsTop;
    scroll.margin = f.margin;
    flow::drawScrollThumb(p, scroll, base, visible, count);
    return PreviewPage{canvas.finish(), base, visible, count > visible ? count : 0};
}

Bitmap Har::card(const Document& doc, UINT side) const {
    Canvas canvas(side);
    const auto S = static_cast<float>(side);
    Painter p(canvas, std::max(8.f, S * .05f), lightTheme(), doc.language);
    const auto& pal = p.pal;
    p.fill(0, 0, S, S, pal.background);
    const float band = S * .19f, m = S * .06f;
    p.fill(0, 0, S, band, kBlue);
    if (S >= 96) {
        const float size = S * .078f;
        p.text(title(doc), m, (band - size * 1.36f) / 2, S - m * 2, band, 0xffffff, Align::left, size, true);
    } else {
        p.fill(m, band * .38f, S * .6f, band * .62f, 0xffffff, .9f);
    }
    // A miniature waterfall of evenly spaced requests.
    const float top = band + m * .8f, bottom = S * .64f, left = m * 1.6f, right = S - m * 1.6f;
    p.rounded(m, top, S - m, bottom, S * .02f, pal.panel);
    const float rowHeight = std::max(3.f, S * .042f);
    const auto rows = std::min(entries_.size(), static_cast<size_t>(std::max(1.f, (bottom - top - m * .5f) / rowHeight)));
    const double whole = std::max(1.0, span());
    for (size_t k = 0; k < rows; ++k) {
        const auto& e = entries_[k * entries_.size() / rows];
        const float y = top + m * .3f + static_cast<float>(k) * rowHeight, h = std::max(2.f, rowHeight * .55f);
        const float span = std::max(S * .012f, (right - left) * static_cast<float>((static_cast<double>(e.wait) + e.receive) / whole));
        const float from = std::min(left + (right - left) * static_cast<float>(offsetOf(e) / whole), right - span);
        const float to = std::min(right, from + span);
        const bool problem = e.status == 0 || e.status >= 400;
        p.fill(from, y, to, y + h, problem ? har::statusColor(e.status, pal) : pal.info, problem ? 1.f : .9f);
    }
    // Counts; the bottom-right corner is left to the type badge.
    const float chipHeight = S * .075f, chipSize = S * .045f, reach = S * .62f;
    float x = m;
    const float y = bottom + m * .7f;
    if (S >= 96) {
        const auto& lang = doc.language;
        std::vector<std::pair<std::wstring, UINT>> chips;
        chips.emplace_back(countNoun(total_, lang, L"request", L"requests"), pal.band);
        chips.emplace_back(sizeText(transferred_, lang), pal.band);
        if (errors_) chips.emplace_back(countNoun(errors_, lang, L"error", L"errors"), pal.bad);
        for (const auto& [label, background] : chips) {
            const float w = Painter::proportional(label, chipSize, true) + chipSize * 1.2f;
            if (x + w > reach) break;
            x += p.chip(label, x, y, chipHeight, background, background == pal.bad ? 0xffffff : pal.text, chipSize) + m * .4f;
        }
        if (!software().empty() && S >= 160)
            p.text(software(), m, y + chipHeight + m * .5f, reach - m, chipHeight, pal.faint, Align::left, chipSize, false);
    }
    auto bitmap = canvas.finish();
    stampBadge(bitmap, doc);
    return bitmap;
}

Bitmap Har::thumbnail(const Document& doc, UINT side) { return card(doc, side); }

Properties Har::properties(const Document& doc) {
    const auto& lang = doc.language;
    Properties p;
    p.lines = total_;
    p.encoding = L"UTF-8";
    p.comment = firstPage_;
    p.details.emplace_back(std::wstring(lang.text(L"Requests")), countText(total_, lang));
    p.details.emplace_back(std::wstring(lang.text(L"Transferred")), sizeText(transferred_, lang));
    p.details.emplace_back(std::wstring(lang.text(L"Time span")), millisText(span(), lang));
    p.details.emplace_back(std::wstring(lang.text(L"Pages")), countText(pages_, lang));
    if (!browser_.empty()) p.details.emplace_back(std::wstring(lang.text(L"Browser")), browser_);
    if (!creator_.empty()) p.details.emplace_back(std::wstring(lang.text(L"Creator")), creator_);
    if (!version_.empty()) p.details.emplace_back(std::wstring(lang.text(L"Version")), tidyUtf8(version_, 24));
    p.details.emplace_back(std::wstring(lang.text(L"Errors")), countText(errors_, lang));
    return p;
}
}

Result<ModelPtr> openHar(Buffer text) {
    auto root = parseJson(chars(text));
    if (!root) return std::unexpected(root.error());
    auto har = std::make_shared<Har>();
    if (!har->parse(*root)) return fail("Not an HTTP archive", WINCODEC_ERR_BADIMAGE);
    return ModelPtr(har);
}
}
