#include "t_structured_support.h"
#include "struct_har.h"
#include "struct_model.h"

namespace {
using namespace tests;
using namespace tests::sdoc;
namespace sx = eve::structured;
namespace har = eve::structured::har;

constexpr double kOmit = -1e9;   // leaves a key out of the generated JSON

// One captured request. The members follow the order of the keys so that designated initialisers read naturally.
struct Call {
    std::string method = "GET";
    std::string url = "https://example.com/";
    std::string started = "2024-05-01T10:00:00.000Z";
    std::string mime = "text/html; charset=UTF-8";
    std::string resource;   // _resourceType
    int status = 200;
    double time = 100, wait = 60, receive = 30;   // milliseconds
    double transfer = 1500;                        // _transferSize
    double bodySize = kOmit, headersSize = kOmit, contentSize = 3000;
};

std::string num(double v) { return std::format("{}", v); }

std::string entry(const Call& c) {
    std::string out = "{";
    if (!c.started.empty()) out += "\"startedDateTime\":" + jsonString(c.started) + ",";
    if (c.time != kOmit) out += "\"time\":" + num(c.time) + ",";
    out += "\"request\":{\"method\":" + jsonString(c.method) + ",\"url\":" + jsonString(c.url) +
           R"(,"httpVersion":"h2","headers":[{"name":"accept","value":"*/*"}],"queryString":[],"cookies":[],"headersSize":-1,"bodySize":0},)";
    out += R"("response":{"status":)" + std::to_string(c.status) + R"(,"statusText":"","httpVersion":"h2","headers":[],"cookies":[],"content":{)";
    if (c.contentSize != kOmit) out += "\"size\":" + num(c.contentSize) + ",";
    out += "\"mimeType\":" + jsonString(c.mime) + R"(},"redirectURL":"")";
    if (c.bodySize != kOmit) out += ",\"bodySize\":" + num(c.bodySize);
    if (c.headersSize != kOmit) out += ",\"headersSize\":" + num(c.headersSize);
    if (c.transfer != kOmit) out += ",\"_transferSize\":" + num(c.transfer);
    out += R"(},"cache":{},"timings":{"blocked":1,"dns":-1,"connect":-1,"ssl":-1,"send":0.2)";
    if (c.wait != kOmit) out += ",\"wait\":" + num(c.wait);
    if (c.receive != kOmit) out += ",\"receive\":" + num(c.receive);
    out += "}";
    if (!c.resource.empty()) out += ",\"_resourceType\":" + jsonString(c.resource);
    return out + "}";
}

constexpr const char* kPages =
    R"([{"startedDateTime":"2024-05-01T10:00:00.000Z","id":"page_1","title":"https://example.com/","pageTimings":{"onContentLoad":300,"onLoad":900}}])";

std::string archive(const std::vector<std::string>& entries, std::string_view pages = kPages) {
    std::string out = R"({"log":{"version":"1.2","creator":{"name":"WebInspector","version":"537.36"},"browser":{"name":"Chrome","version":"120.0.6099.109"},"pages":)";
    out += pages;
    out += R"(,"entries":[)";
    for (size_t i = 0; i < entries.size(); ++i) out += (i ? "," : "") + entries[i];
    return out + "]}}";
}

// Eight requests: every status class, a failed request, five resource types and a capture of 2.5 s.
std::vector<std::string> mixedEntries() {
    return {
        entry({.status = 200, .time = 120, .wait = 80, .receive = 40, .transfer = 1500}),
        entry({.url = "https://cdn.example.com/static/app.js", .started = "2024-05-01T10:00:00.150Z", .mime = "application/javascript",
               .status = 200, .time = 200, .wait = 120, .receive = 80, .transfer = 42000}),
        entry({.url = "https://cdn.example.com/static/style.css", .started = "2024-05-01T10:00:00.160Z", .mime = "text/css", .status = 304,
               .time = 30, .wait = 25, .receive = 5, .transfer = 300}),
        entry({.method = "POST", .url = "https://api.example.com/v1/login", .started = "2024-05-01T10:00:00.400Z", .mime = "application/json",
               .status = 401, .time = 250, .wait = 200, .receive = 50, .transfer = 600}),
        entry({.url = "https://example.com/missing.png", .started = "2024-05-01T10:00:00.500Z", .mime = "image/png", .status = 404,
               .time = 90, .wait = 60, .receive = 30, .transfer = 700}),
        entry({.url = "https://api.example.com/v1/items", .started = "2024-05-01T10:00:00.700Z", .mime = "application/json", .status = 500,
               .time = 300, .wait = 250, .receive = 50, .transfer = 200}),
        entry({.url = "https://tracker.example.net/pixel.gif", .started = "2024-05-01T10:00:00.900Z", .mime = "x-unknown", .status = 0,
               .time = 5, .wait = kOmit, .receive = kOmit, .transfer = 0, .contentSize = 0}),
        entry({.url = "https://example.com/font.woff2", .started = "2024-05-01T10:00:01.000Z", .mime = "font/woff2", .status = 200,
               .time = 1500, .wait = 1000, .receive = 500, .transfer = 18000}),
    };
}
constexpr int kMixedStatuses[]{200, 200, 304, 401, 404, 500, 0, 200};
constexpr uint64_t kMixedBytes = 1500 + 42000 + 300 + 600 + 700 + 200 + 0 + 18000;

// Thousands of requests with distinct URLs and start times.
std::string bigArchive(size_t count) {
    std::vector<std::string> entries;
    entries.reserve(count);
    for (size_t i = 0; i < count; ++i)
        entries.push_back(entry({.url = std::format("https://h{}.example.com/p/{}/item.js", i % 40, i),
                                 .started = std::format("2024-05-01T{:02}:{:02}:{:02}.000Z", 10 + i / 3600, i / 60 % 60, i % 60),
                                 .status = i % 7 == 3 ? 404 : 200,
                                 .time = 50.0 + static_cast<double>(i % 90), .wait = 30, .receive = 20}));
    return archive(entries);
}

UINT rowCentre(const har::Frame& f, size_t row) { return static_cast<UINT>(f.rowsTop + static_cast<float>(row) * f.step + f.step / 2); }

// ---- properties ------------------------------------------------------------------------------------------------
EVE_TEST(structured_har_properties) {
    auto doc = openEnglishText(".har", archive(mixedEntries()));
    const auto p = props(doc);
    CHECK(p.lines == 8);
    CHECK(p.comment == L"https://example.com/");
    CHECK(detailOrEmpty(p, L"Requests") == L"8");
    CHECK(detailOrEmpty(p, L"Errors") == L"4");   // 401, 404, 500 and the request that got no answer; the 304 is fine
    CHECK(detailOrEmpty(p, L"Transferred") == sizeText(kMixedBytes, doc.language));
    CHECK(detailOrEmpty(p, L"Transferred") == L"61.8 KiB");
    CHECK(detailOrEmpty(p, L"Time span") == L"2.50 s");   // first start to last end: 1.0 s + 1.5 s
    CHECK(detailOrEmpty(p, L"Pages") == L"1");
    CHECK(detailOrEmpty(p, L"Browser") == L"Chrome 120.0.6099.109");
    CHECK(detailOrEmpty(p, L"Creator") == L"WebInspector 537.36");
    CHECK(detailOrEmpty(p, L"Version") == L"1.2");
    validate(thumb(doc, 128), 128);
}

EVE_TEST(structured_har_time_and_size_fallbacks) {
    const auto single = [](const Call& call) { return props(openEnglishText(".har", archive({entry(call)}))); };
    // Without "time" the phases add up (ssl is part of connect); the size is body + headers.
    auto p = single({.time = kOmit, .wait = 50, .receive = 39, .transfer = kOmit, .bodySize = 500, .headersSize = 200});
    CHECK(detailOrEmpty(p, L"Time span") == L"90 ms");
    CHECK(detailOrEmpty(p, L"Transferred") == L"700 B");
    // A negative transfer size (Chrome's "unknown") and an unknown body fall back to the content size.
    p = single({.time = 250, .transfer = -1, .bodySize = -1, .headersSize = 100, .contentSize = 2048});
    CHECK(detailOrEmpty(p, L"Time span") == L"250 ms");
    CHECK(detailOrEmpty(p, L"Transferred") == L"2.0 KiB");
    // Negative durations count for nothing (only the constant "blocked" and "send" phases of the fixture remain).
    p = single({.time = -1, .wait = -1, .receive = -1, .transfer = kOmit, .contentSize = kOmit});
    CHECK(detailOrEmpty(p, L"Time span") == L"1 ms");
    CHECK(detailOrEmpty(p, L"Transferred") == L"0 B");
    CHECK(detailOrEmpty(p, L"Requests") == L"1");
    // An enormous duration is capped instead of drawing a bar that is a billion years long.
    p = single({.time = 1e300, .wait = 1e300, .receive = 1e300});
    CHECK(!detailOrEmpty(p, L"Time span").empty());
    CHECK(detailOrEmpty(p, L"Time span") != L"-");
}

EVE_TEST(structured_har_extreme_values_render) {
    const auto text = archive({entry({.started = "1970-01-01T00:00:00Z", .time = 1e300, .wait = -5, .receive = 1e300}),
                               entry({.started = "9999-12-31T23:59:59.999Z", .time = -5, .wait = kOmit, .receive = kOmit, .transfer = 1e300}),
                               entry({.started = "", .time = 0, .wait = 0, .receive = 0, .transfer = 0}),
                               entry({.started = "2024-13-45T99:99:99Z", .status = 99999, .time = 2, .transfer = 9e18})});
    auto doc = openEnglishText(".har", text);
    const auto p = props(doc);
    CHECK(p.lines == 4);
    CHECK(!detailOrEmpty(p, L"Transferred").empty());
    validate(page(doc, 512).bitmap, 512);
    validate(thumb(doc, 256), 256);
}

// ---- the table -------------------------------------------------------------------------------------------------
EVE_TEST(structured_har_status_chips_are_coloured_by_class) {
    auto doc = openEnglishText(".har", archive(mixedEntries()));
    const auto preview = page(doc, 512);
    validate(preview.bitmap, 512);
    CHECK(preview.total == 0);
    CHECK(preview.first == 0);
    CHECK(preview.visible == 8);
    const auto f = har::frameFor(512);
    CHECK(f.status.shown);
    const auto& pal = sx::paletteFor(lightTheme());
    for (size_t row = 0; row < 8; ++row) {
        const auto x = static_cast<UINT>(f.status.x) + 3, y = rowCentre(f, row);
        CHECK(isColor(preview.bitmap, x, y, har::statusColor(kMixedStatuses[row], pal)));
    }
    // The classes really are different colours: 2xx green, 3xx blue, 4xx orange, 5xx and failures red.
    CHECK(har::statusColor(200, pal) != har::statusColor(304, pal));
    CHECK(har::statusColor(304, pal) != har::statusColor(404, pal));
    CHECK(har::statusColor(404, pal) != har::statusColor(500, pal));
    CHECK(har::statusColor(0, pal) == har::statusColor(503, pal));
    CHECK(har::statusColor(201, pal) == har::statusColor(299, pal));
    CHECK(har::statusColor(101, pal) == pal.neutral);
    CHECK(!isColor(preview.bitmap, static_cast<UINT>(f.status.x) + 3, rowCentre(f, 0), pal.bad));
    CHECK(har::statusLabel(0) == L"ERR");
    CHECK(har::statusLabel(404) == L"404");
}

EVE_TEST(structured_har_method_chips_flag_writes) {
    auto doc = openEnglishText(".har", archive(mixedEntries()));
    const auto preview = page(doc, 512);
    const auto f = har::frameFor(512);
    const auto& pal = sx::paletteFor(lightTheme());
    CHECK(f.method.shown);
    const auto x = static_cast<UINT>(f.method.x) + 2;
    CHECK(isColor(preview.bitmap, x, rowCentre(f, 0), sx::blend(pal.background, pal.accent, .2)));   // GET
    CHECK(isColor(preview.bitmap, x, rowCentre(f, 3), sx::blend(pal.background, pal.warn, .2)));     // POST
}

EVE_TEST(structured_har_waterfall_bars_follow_the_timeline) {
    auto doc = openEnglishText(".har", archive(mixedEntries()));
    const auto preview = page(doc, 512);
    const auto f = har::frameFor(512);
    const auto& pal = sx::paletteFor(lightTheme());
    CHECK(f.wave.shown);
    const auto at = [&](double fraction) { return static_cast<UINT>(f.wave.x + f.wave.w * static_cast<float>(fraction)); };
    // The font request starts after 1 s of the 2.5 s capture and ends with a download of 500 ms.
    const auto last = rowCentre(f, 7);
    CHECK(isColor(preview.bitmap, at(0.9), last, pal.info));
    CHECK(!isColor(preview.bitmap, at(0.2), last, pal.info));
    CHECK(!isColor(preview.bitmap, at(0.2), last, pal.ok));
    // A failed or refused request is one solid bar in its status colour, at its place in time (500 ms in).
    const auto notFound = rowCentre(f, 4);
    CHECK(isColor(preview.bitmap, at(0.2) + 1, notFound, pal.warn));
    CHECK(!isColor(preview.bitmap, at(0.6), notFound, pal.warn));
    const auto refused = rowCentre(f, 6);
    CHECK(isColor(preview.bitmap, at(0.36) + 1, refused, pal.bad));
    // The first request starts at the very beginning: the bar begins on the left edge of the column.
    CHECK(!identical(preview.bitmap, take(doc.handler->render_thumbnail(doc, 512))));
    const auto first = rowCentre(f, 0);
    CHECK(pixel(preview.bitmap, at(0.0) + 1, first) != pixel(preview.bitmap, at(0.5), first));

    // A request that begins when the capture ends and takes no time is still a visible bar, inside its column.
    auto edge = openEnglishText(".har", archive({entry({.time = 1000, .wait = 900, .receive = 100}),
                                                 entry({.started = "2024-05-01T10:00:01.000Z", .status = 500, .time = 0, .wait = 0, .receive = 0})}));
    const auto ends = page(edge, 512);
    CHECK(isColor(ends.bitmap, static_cast<UINT>(f.wave.x + f.wave.w) - 1, rowCentre(f, 1), pal.bad));
    CHECK(isColor(ends.bitmap, static_cast<UINT>(f.wave.x + f.wave.w) - 2, rowCentre(f, 1), pal.bad));
}

EVE_TEST(structured_har_columns_fit_every_size) {
    for (const UINT side : {48u, 96u, 160u, 240u, 320u, 384u, 512u, 640u, 768u, 1024u, 1600u, 2048u}) {
        const auto f = har::frameFor(side);
        CHECK(f.capacity >= 1);
        CHECK(f.rowsTop + static_cast<float>(f.capacity) * f.step <= static_cast<float>(side) + 0.01f || f.capacity == 1);
        CHECK((f.tilesBottom > f.tilesTop) == (side >= 240));
        CHECK(f.status.shown && f.url.shown);
        const har::Frame::Column* columns[]{&f.method, &f.status, &f.url, &f.type, &f.size, &f.time, &f.wave};
        float end = 0;
        for (const auto* c : columns) {
            if (!c->shown) continue;
            CHECK(c->w > 0);
            CHECK(c->x >= end - 0.01f);   // no overlap, left to right
            end = c->x + c->w;
        }
        CHECK(end <= static_cast<float>(side) - f.margin + 6.f);
        if (side >= 320) CHECK(f.url.w >= f.width * 0.3f);
    }
    // More room shows more columns.
    const auto narrow = har::frameFor(240), wide = har::frameFor(1024);
    const auto shown = [](const har::Frame& f) { return int(f.method.shown) + f.type.shown + f.size.shown + f.time.shown + f.wave.shown; };
    CHECK(shown(wide) == 5);
    CHECK(shown(narrow) < shown(wide));
}

EVE_TEST(structured_har_urls_show_host_apart_from_path) {
    const auto plain = har::shownUrl("https://example.com/a/b?x=1#frag");
    CHECK(plain.text == L"example.com/a/b?x=1#frag");
    CHECK(plain.hostEnd == 11);
    const auto insecure = har::shownUrl("http://example.com:8080/x");
    CHECK(insecure.text == L"http://example.com:8080/x");   // only https is implied
    CHECK(insecure.hostEnd == 23);
    CHECK(har::shownUrl("HTTPS://Example.COM").text == L"Example.COM");
    CHECK(har::shownUrl("wss://host/socket").text == L"wss://host/socket");
    const auto hostOnly = har::shownUrl("https://example.com");
    CHECK(hostOnly.hostEnd == hostOnly.text.size());
    CHECK(har::shownUrl("//cdn.example.com/lib.js").hostEnd == 0);
    CHECK(har::shownUrl("").text.empty());
    // Credentials are shown: nothing is redacted, nothing is followed.
    CHECK(har::shownUrl("https://user:secret@example.com/").text == L"user:secret@example.com/");
    // Data URLs are cut short, whatever follows.
    const auto data = har::shownUrl("data:image/png;base64," + std::string(5000, 'A'));
    CHECK(data.text.size() <= 64 && data.text.ends_with(L"\u2026") && data.hostEnd == 0);
}

EVE_TEST(structured_har_hostile_urls_and_text) {
    // Control characters and bidirectional overrides cannot disguise a URL.
    const auto shown = har::shownUrl("https://exa\xE2\x80\xAEmple.com/\x01\x02pa\x1B[31mth\t\n\xE2\x81\xA6x");
    for (const auto c : shown.text) {
        CHECK(c >= 0x20 && c != 0x7f);
        CHECK(c != 0x202e && c != 0x2066 && c != 0x200b);
    }
    CHECK(shown.text.find(L'?') != std::wstring::npos);
    // A megabyte of URL, and a URL that is all multi-byte characters.
    const auto huge = har::shownUrl("https://example.com/" + std::string(1'000'000, 'p'));
    CHECK(huge.text.size() <= har::kUrlChars);
    CHECK(huge.text.ends_with(L"\u2026"));
    const auto wide = har::shownUrl("https://example.com/" + std::string(60000, '\xE2') + std::string(60000, '\x82'));
    CHECK(wide.text.size() <= har::kUrlChars);
    const auto text = archive({entry({.url = "https://example.com/" + std::string(1'000'000, 'p'), .mime = std::string(5000, 'm')}),
                               entry({.method = std::string(500, 'X'), .url = "https://exa\xE2\x80\xAEmple.com/\x01\x02"}),
                               entry({.method = "get", .url = "javascript:alert(1)"}), entry({.url = "file:///C:/Windows/notepad.exe"})});
    auto doc = openEnglishText(".har", text);
    CHECK(props(doc).lines == 4);
    validate(page(doc, 512).bitmap, 512);
    // Page titles and producer names are text as well.
    const auto pages = R"([{"title":"evil\u202e\u0001title\u001b[0m","id":"p"}])";
    auto titled = openEnglishText(".har", archive({entry({})}, pages));
    const auto p = props(titled);
    CHECK(p.comment.find(L'\u202e') == std::wstring::npos);
    CHECK(p.comment.find(L'\u0001') == std::wstring::npos);
    CHECK(p.comment.find(L"title") != std::wstring::npos);
}

// ---- odd documents ---------------------------------------------------------------------------------------------
EVE_TEST(structured_har_odd_but_valid_documents) {
    const auto text = std::string(R"({"log":{"version":1.2,"creator":"x","browser":[],"pages":"none","entries":[1,null,"x",[],{},)") +
                      R"({"startedDateTime":5,"time":"12","request":7,"response":{"status":"404","content":{"size":"n/a","mimeType":5},"_transferSize":"300"},"timings":[]},)" +
                      R"({"startedDateTime":"not a date","time":1e999,"request":{"method":5,"url":["a"]},"response":{"status":-5,"headersSize":"x","bodySize":null}},)" +
                      R"({"response":{"status":1e20},"timings":{"wait":"slow","receive":false}},)" +
                      R"({"response":{"status":404.7}}]}})";
    auto doc = openEnglishText(".har", text);
    const auto p = props(doc);
    CHECK(p.lines == 5);   // only the objects are requests
    CHECK(detailOrEmpty(p, L"Errors") == L"5");   // {} got no answer, 404 as text, -5, 1e20 and 404.7
    CHECK(detailOrEmpty(p, L"Version") == L"1.2");
    CHECK(!detail(p, L"Creator"));
    CHECK(!detail(p, L"Browser"));
    CHECK(detailOrEmpty(p, L"Pages") == L"0");
    CHECK(detailOrEmpty(p, L"Transferred") == L"300 B");
    validate(page(doc, 384).bitmap, 384);
    validate(thumb(doc, 384), 384);
}

EVE_TEST(structured_har_empty_archive) {
    auto doc = openEnglishText(".har", R"({"log":{"version":"1.2","creator":{"name":"x","version":"1"},"entries":[]}})");
    const auto p = props(doc);
    CHECK(p.lines == 0);
    CHECK(detailOrEmpty(p, L"Requests") == L"0");
    CHECK(detailOrEmpty(p, L"Errors") == L"0");
    CHECK(detailOrEmpty(p, L"Time span") == L"0 ms");
    const auto preview = page(doc, 384);
    validate(preview.bitmap, 384);
    CHECK(preview.total == 0 && preview.visible == 0);
    validate(thumb(doc, 200), 200);
    auto french = openFrench(".har", bytes(R"({"log":{"entries":[]}})"));
    CHECK(difference(page(french, 384).bitmap, preview.bitmap) > 0.0005);   // "Aucune requête"
}

EVE_TEST(structured_har_invalid_documents_fail_gracefully) {
    const auto failsWith = [](std::string_view text, std::string_view message) {
        auto doc = openEnglishText(".har", text);
        for (int kind = 0; kind < 3; ++kind) {
            const auto error = kind == 0   ? doc.handler->read_properties(doc).error_or(ExtError{})
                               : kind == 1 ? doc.handler->render_thumbnail(doc, 96).error_or(ExtError{})
                                           : doc.handler->render_preview(doc, 96).error_or(ExtError{});
            CHECK(error.message == message);
        }
    };
    failsWith(R"({"log":{"version":"1.2","entries":[{"request":)", "Invalid JSON document");       // truncated
    failsWith(R"({"log":{"version":"1.2","entries":[],}})", "Invalid JSON document");               // trailing comma
    failsWith(R"({"log":{"version":"1.2","entries":[]}} trailing)", "Invalid JSON document");
    failsWith(R"({"log":{"version":"1.2"}})", "Not an HTTP archive");                               // no entries
    failsWith(R"({"log":{"version":"1.2","entries":{}}})", "Not an HTTP archive");
    failsWith(R"({"log":{"version":"1.2","entries":"none"}})", "Not an HTTP archive");
    failsWith(R"({"log":{"creator":{},"entries":null}})", "Not an HTTP archive");
}

// ---- thumbnails ------------------------------------------------------------------------------------------------
EVE_TEST(structured_har_thumbnail_is_a_capture_card) {
    auto doc = openEnglishText(".har", archive(mixedEntries()));
    const auto card = thumb(doc, 256);
    validate(card, 256);
    CHECK(card.width == 256 && card.height == 256);
    CHECK(isColor(card, 230, 3, 0x1f6fd0));   // the blue band
    CHECK(isColor(card, 128, 5, 0x1f6fd0));
    const auto& pal = sx::paletteFor(lightTheme());
    // Failed requests show in red in the miniature waterfall and in an errors chip, clear of the badge corner.
    CHECK(countColorIn(card, pal.bad, 0, 64, 230, 215) > 30);
    const auto clean = thumb(openEnglishText(".har", archive({entry({}), entry({.url = "https://example.com/a.js", .status = 200}),
                                                              entry({.url = "https://example.com/b.css", .status = 304})})), 256);
    CHECK(countColorIn(clean, pal.bad, 0, 64, 230, 215) == 0);
    CHECK(difference(card, clean) > 0.01);
    for (const UINT side : {16u, 32u, 48u, 64u, 96u, 128u, 512u}) validate(thumb(doc, side), side);
    // The same capture with another page title has another card (the title is on the band).
    const auto titled = thumb(openEnglishText(".har", archive(mixedEntries(), R"([{"title":"Checkout page"}])")), 256);
    CHECK(difference(card, titled) > 0.001);
}

// ---- scrolling -------------------------------------------------------------------------------------------------
EVE_TEST(structured_har_scrolls_by_rows) {
    auto doc = openEnglishText(".har", bigArchive(20000));
    const auto f = har::frameFor(512);
    const auto top = page(doc, 512);
    validate(top.bitmap, 512);
    CHECK(top.first == 0);
    CHECK(top.total == 20000);
    CHECK(top.visible == f.capacity);
    CHECK(props(doc).lines == 20000);
    CHECK(detailOrEmpty(props(doc), L"Requests") == L"20,000");

    const auto middle = page(doc, 512, 9000);
    CHECK(middle.first == 9000 && middle.visible == top.visible && middle.total == 20000);
    CHECK(difference(top.bitmap, middle.bitmap) > 0.02);
    CHECK(difference(middle.bitmap, page(doc, 512, 9001).bitmap) > 0.01);   // one row at a time

    const auto bottom = page(doc, 512, 20000);   // past the end: clamped, the last page stays full
    CHECK(bottom.visible == top.visible);
    CHECK(bottom.first == 20000 - bottom.visible);
    CHECK(identical(bottom.bitmap, page(doc, 512, std::numeric_limits<size_t>::max() / 2).bitmap));
    CHECK(identical(bottom.bitmap, page(doc, 512, 20000 - top.visible).bitmap));
    CHECK(!identical(bottom.bitmap, page(doc, 512, 20000 - top.visible - 1).bitmap));
    // The scroll thumb sits at the right edge, at the top of the list first and at the bottom last.
    const UINT x = 508;
    CHECK(pixel(top.bitmap, x, 110) != pixel(top.bitmap, x, 300));
    CHECK(pixel(bottom.bitmap, x, 110) == pixel(bottom.bitmap, x, 300));
    CHECK(pixel(bottom.bitmap, x, 500) != pixel(bottom.bitmap, x, 300));
    CHECK(identical(take(doc.handler->render_preview(doc, 512)), top.bitmap));
    // A bigger pane shows more rows of the same capture.
    const auto large = page(doc, 1024);
    CHECK(large.visible > top.visible && large.total == 20000);
}

EVE_TEST(structured_har_page_render_is_fast) {
    auto doc = openEnglishText(".har", bigArchive(20000));
    (void)page(doc, 768);
    // The best page of a dozen: a busy machine slows single renders down but never all of them.
    double best = 1e9;
    for (int i = 0; i < 12; ++i) {
        const auto start = std::chrono::steady_clock::now();
        (void)page(doc, 768, static_cast<size_t>(i) * 1511);
        best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    std::cout << "  har page render: " << best << " ms" << std::endl;
    CHECK(best < 150);   // unoptimised debug build; the release build is well under 30 ms
}

EVE_TEST(structured_har_entry_budget) {
    // 210,000 requests: the first 200,000 are stored and drawn, the rest only counted.
    std::string text = R"({"log":{"version":"1.2","entries":[)";
    text.reserve(20'000'000);
    for (int i = 0; i < 210000; ++i) {
        if (i) text += ',';
        text += i < 200000 ? R"({"request":{"method":"GET","url":"https://e.co/1"},"response":{"status":200}})"
                           : R"({"request":{"method":"GET","url":"https://e.co/2"},"response":{"status":500}})";
    }
    text += "]}}";
    auto doc = openEnglishText(".har", text);
    const auto p = props(doc);
    CHECK(p.lines == 210000);
    CHECK(detailOrEmpty(p, L"Requests") == L"210,000");
    CHECK(detailOrEmpty(p, L"Errors") == L"10,000");
    const auto last = page(doc, 512, std::numeric_limits<size_t>::max());
    validate(last.bitmap, 512);
    CHECK(last.total == 200001);   // the stored requests and a "10,000 more items" row
    CHECK(last.first + last.visible == last.total);
}

// ---- localisation ----------------------------------------------------------------------------------------------
EVE_TEST(structured_har_french_labels) {
    const auto text = archive(mixedEntries());
    auto english = openEnglishText(".har", text);
    auto french = openFrench(".har", bytes(text));
    const auto p = props(french);
    CHECK(detailOrEmpty(p, L"Requêtes") == L"8");
    CHECK(detailOrEmpty(p, L"Erreurs") == L"4");
    CHECK(detailOrEmpty(p, L"Durée totale") == L"2,50 s");
    CHECK(detailOrEmpty(p, L"Transféré").find(L"Kio") != std::wstring::npos);
    CHECK(detailOrEmpty(p, L"Navigateur") == L"Chrome 120.0.6099.109");
    CHECK(detailOrEmpty(p, L"Créateur") == L"WebInspector 537.36");
    CHECK(!detail(p, L"Requests") && !detail(p, L"Errors") && !detail(p, L"Browser"));
    CHECK(difference(page(english, 512).bitmap, page(french, 512).bitmap) > 0.001);   // header, tiles, columns, times
    CHECK(difference(thumb(english, 256), thumb(french, 256)) > 0.0005);              // "8 requests" -> "8 requêtes"
    CHECK(french.language.text(L"Not an HTTP archive") != L"Not an HTTP archive");
    CHECK(french.language.text(L"HTTP Archive") == L"Archive HTTP");
    for (const auto label : {L"Method", L"Status", L"Size", L"Time", L"Waterfall", L"No requests", L"requests", L"errors"})
        CHECK(french.language.text(label) != label);
}

// ---- limits, probes, robustness --------------------------------------------------------------------------------
EVE_TEST(structured_har_size_limits) {
    const std::string start = R"({"log":{"version":"1.2","entries":[)";
    auto huge = std::make_shared<Declared>(1ull << 30, start);   // 1 GB declared: refused, nothing read beyond the probe window
    auto opened = openStream(".har", huge);
    CHECK(opened);
    const auto refused = opened->handler->read_properties(*opened);
    CHECK(!refused);
    CHECK(refused.error().message == "Format size limit exceeded");
    CHECK(huge->requested <= 65536);
    auto over = std::make_shared<Declared>(64ull * 1024 * 1024 + 1, start);
    auto overDoc = take(openStream(".har", over));
    CHECK(!overDoc.handler->render_thumbnail(overDoc, 64));
    CHECK(!overDoc.handler->render_preview(overDoc, 64));
    CHECK(over->requested <= 65536);

    // 61 MB served on demand: 15,000 requests of 4 KiB each (long header values) and a final empty one.
    auto stream = std::make_shared<RecordStream>();
    stream->head = start;
    stream->tail = "{}]}}";
    stream->recordSize = 4096;
    stream->count = 15000;
    stream->record = [](uint64_t i) {
        const std::string head = std::format(R"({{"request":{{"method":"GET","url":"https://example.com/{:08}","headers":[{{"name":"x","value":")", i);
        const std::string tail = R"("}]},"response":{"status":200}},)";
        return head + std::string(4096 - head.size() - tail.size(), 'v') + tail;
    };
    auto doc = take(openStream(".har", stream));
    doc.language = take(Language::parse("en"));
    const auto p = props(doc);
    CHECK(p.lines == 15001);
    CHECK(detailOrEmpty(p, L"Errors") == L"1");
    validate(page(doc, 384, 14990).bitmap, 384);
}

EVE_TEST(structured_har_deep_nesting_is_refused) {
    const auto text = R"({"log":{"version":"1.2","entries":[],"_extra":)" + std::string(10000, '[') + std::string(10000, ']') + "}}";
    auto doc = openEnglishText(".har", text);
    const auto refused = doc.handler->read_properties(doc);
    CHECK(!refused);
    CHECK(refused.error().message == "JSON document is nested too deeply");
    CHECK(!doc.handler->render_thumbnail(doc, 128));
    CHECK(!doc.handler->render_preview(doc, 128));
    std::string objects, ends;
    for (int i = 0; i < 9000; ++i) {
        objects += "{\"a\":";
        ends += "}";
    }
    auto nested = openEnglishText(".har", R"({"log":{"version":"1.2","entries":[{"request":{"url":"x"},"_initiator":)" + objects + "1" + ends + "}]}}");
    CHECK(!nested.handler->read_properties(nested));
    // Reasonable nesting is fine.
    std::string arrays = std::string(100, '[') + std::string(100, ']');
    auto fine = openEnglishText(".har", R"({"log":{"version":"1.2","entries":[{"request":{"url":"x"},"_initiator":)" + arrays + "}]}}");
    CHECK(props(fine).lines == 1);
}

EVE_TEST(structured_har_probe) {
    const auto& handler = structuredDoc();
    const auto accepts = [&](std::string_view text, std::string ext = ".har") { return handler.probe(ext, bytes(text)); };
    CHECK(accepts(R"({"log":{"version":"1.2","creator":{"name":"x"},"entries":[]}})"));
    CHECK(accepts("\xEF\xBB\xBF\n {\"log\": {\"entries\": []}}"));
    CHECK(accepts(R"({"log":{"pages":[],"entries":[]}})"));
    // The probe only sees a 64 KiB prefix: the entries may lie far beyond it.
    CHECK(accepts(R"({"log":{"version":"1.2","creator":{"name":")" + std::string(70000, 'x')));
    CHECK(!accepts(R"({"log":{}})"));
    CHECK(!accepts(R"({"log":"text"})"));
    CHECK(!accepts(R"({"entries":[]})"));
    CHECK(!accepts(R"([{"log":{"entries":[]}}])"));
    CHECK(!accepts(R"({"nbformat":4,"cells":[]})"));
    CHECK(!accepts(R"({"type":"FeatureCollection","features":[]})"));
    CHECK(!accepts("<gpx/>"));
    CHECK(!accepts(R"({"log":{"entries":[]}})", ".json"));
    CHECK(!accepts(""));
    CHECK(!HandlerRegistry{}.open(".har", take(IByteStream::fromMemory(bytes(R"({"nbformat":4,"cells":[]})")))));
    CHECK(HandlerRegistry{}.open(".har", take(IByteStream::fromMemory(bytes(R"({"log":{"entries":[]}})")))));
}

EVE_TEST(structured_har_fuzz) {
    fuzz(".har", bytes(archive(mixedEntries())), 120);
    fuzz(".har", bytes(archive({entry({.url = "https://example.com/\xC3\xA9\xE2\x82\xAC"}), entry({.status = 0, .time = kOmit})}, "[]")), 64, 31);
    fuzz(".har", bytes(R"({"log":{"version":1.2,"entries":[{"response":{"status":"404"},"time":"12"},5,{}]}})"), 64, 5);
}
}
