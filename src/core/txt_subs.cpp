#include "txt_subs.h"

namespace eve::txt {
namespace {
constexpr size_t npos = View::npos;
constexpr size_t maxCues = 200000;
constexpr double maxSeconds = 359999;   // 99:59:59, the widest clock the view draws

bool digit(wchar_t c) noexcept { return c >= L'0' && c <= L'9'; }
bool alpha(wchar_t c) noexcept { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'); }
bool blank(wchar_t c) noexcept { return c == L' ' || c == L'\t' || c == L'\u00a0' || c == L'\u3000'; }
View trimmed(View s) noexcept {
    while (!s.empty() && blank(s.front())) s.remove_prefix(1);
    while (!s.empty() && blank(s.back())) s.remove_suffix(1);
    return s;
}
bool startsWith(View s, View prefix) noexcept {
    if (s.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i)
        if ((s[i] | 0x20) != (prefix[i] | 0x20) && s[i] != prefix[i]) return false;
    return true;
}
std::wstring lowered(View s) {
    std::wstring out(s);
    for (auto& c : out) if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c + 32);
    return out;
}
bool number(View s, uint64_t& value) noexcept {
    if (s.empty() || s.size() > 12) return false;
    value = 0;
    for (const auto c : s) {
        if (!digit(c)) return false;
        value = value * 10 + static_cast<uint64_t>(c - L'0');
    }
    return true;
}

// Next occurrence of one character, found once and reused while a scan moves forward: a run of openers without a
// closer costs one search instead of one per opener.
struct Next {
    View s;
    wchar_t c;
    size_t at{};
    bool searched{};
    size_t operator()(size_t from) noexcept {
        if (!searched || (at != npos && at < from)) {
            at = s.find(c, from);
            searched = true;
        }
        return at;
    }
};

// Reads [h:]mm:ss[.,fraction] at `pos`.
bool readClock(View s, size_t& pos, double& seconds) noexcept {
    size_t i = pos;
    double parts[3]{};
    int count = 0;
    for (;;) {
        size_t j = i;
        double value = 0;
        while (j < s.size() && digit(s[j]) && j - i < 9) value = value * 10 + (s[j++] - L'0');
        if (j == i) return false;
        parts[count++] = value;
        i = j;
        if (count < 3 && i < s.size() && s[i] == L':') { ++i; continue; }
        break;
    }
    if (count < 2) return false;
    double fraction = 0;
    if (i + 1 < s.size() && (s[i] == L'.' || s[i] == L',') && digit(s[i + 1])) {
        double scale = .1;
        for (++i; i < s.size() && digit(s[i]); ++i, scale /= 10) fraction += (s[i] - L'0') * scale;
    }
    seconds = count == 3 ? parts[0] * 3600 + parts[1] * 60 + parts[2] : parts[0] * 60 + parts[1];
    seconds = std::min(seconds + fraction, maxSeconds);
    pos = i;
    return true;
}

// Removes styling: <i>, <font ...>, <c.name>, <v Speaker>, <00:01.000> and {\an8} blocks; decodes a few entities.
std::wstring plain(View s) {
    std::wstring out;
    out.reserve(s.size());
    Next angle{s, L'>'}, brace{s, L'}'};
    for (size_t i = 0; i < s.size(); ++i) {
        const wchar_t c = s[i];
        if (c == L'<' && i + 1 < s.size() && (alpha(s[i + 1]) || s[i + 1] == L'/' || digit(s[i + 1]))) {
            const auto close = angle(i);
            if (close != npos && close - i < 200) { i = close; continue; }
        }
        if (c == L'{' && i + 1 < s.size() && s[i + 1] == L'\\') {
            const auto close = brace(i);
            if (close != npos) { i = close; continue; }
        }
        if (c == L'&') {
            static constexpr std::pair<View, wchar_t> entities[]{{L"&amp;", L'&'}, {L"&lt;", L'<'}, {L"&gt;", L'>'},
                {L"&quot;", L'"'}, {L"&apos;", L'\''}, {L"&nbsp;", L' '}, {L"&lrm;", L'\0'}, {L"&rlm;", L'\0'}};
            const auto hit = std::ranges::find_if(entities, [&](const auto& e) { return s.substr(i).starts_with(e.first); });
            if (hit != std::end(entities)) {
                if (hit->second) out += hit->second;
                i += hit->first.size() - 1;
                continue;
            }
        }
        out += c;
    }
    return std::wstring(trimmed(out));
}
std::wstring joined(const Model& m, size_t from, size_t to) {
    std::wstring text;
    for (size_t k = from; k < to; ++k) {
        auto piece = plain(trimmed(m.line(k)));
        if (piece.empty()) continue;
        if (!text.empty()) text += L'\n';
        text += piece;
    }
    return text;
}

bool timing(View line, Cue& cue) noexcept {
    const auto arrow = line.find(L"-->");
    if (arrow == npos) return false;
    const View left = trimmed(line.substr(0, arrow)), right = trimmed(line.substr(arrow + 3));
    size_t p = 0;
    double start{}, end{};
    if (!readClock(left, p, start)) return false;
    p = 0;
    if (!readClock(right, p, end)) return false;
    cue.start = start;
    cue.end = std::max(start, end);
    return true;
}

// SubRip and WebVTT: blocks separated by blank lines; NOTE/STYLE/REGION blocks and the header have no timing line.
void blocks(const Model& m, Subs& subs) {
    const size_t n = m.lines.size();
    for (size_t i = 0; i < n && subs.cues.size() < maxCues;) {
        if (trimmed(m.line(i)).empty()) { ++i; continue; }
        size_t j = i;
        while (j < n && !trimmed(m.line(j)).empty()) ++j;
        // A block normally holds one cue; a file without blank lines between cues is still split at its timing lines.
        std::vector<std::pair<size_t, Cue>> heads;
        for (size_t k = i; k < j; ++k) {
            Cue cue;
            if (timing(m.line(k), cue)) heads.emplace_back(k, cue);
        }
        for (size_t h = 0; h < heads.size() && subs.cues.size() < maxCues; ++h) {
            auto& [at, cue] = heads[h];
            size_t stop = h + 1 < heads.size() ? heads[h + 1].first : j;
            uint64_t id{}, tail{};
            const bool tagged = at > i && number(trimmed(m.line(at - 1)), id) && id < 0xffffffff;
            if (h + 1 < heads.size() && stop > at + 1 && number(trimmed(m.line(stop - 1)), tail)) --stop;
            cue.number = tagged ? static_cast<uint32_t>(id) : static_cast<uint32_t>(subs.cues.size() + 1);
            cue.text = joined(m, at + 1, stop);
            if (!cue.text.empty()) subs.cues.push_back(std::move(cue));
        }
        i = j;
    }
}

std::vector<View> fieldsOf(View s, size_t count) {
    std::vector<View> fields;
    while (fields.size() + 1 < count) {
        const auto comma = s.find(L',');
        if (comma == npos) break;
        fields.push_back(s.substr(0, comma));
        s.remove_prefix(comma + 1);
    }
    fields.push_back(s);
    return fields;
}
bool drawing(View block) noexcept {
    for (auto at = block.find(L"\\p"); at != npos; at = block.find(L"\\p", at + 2))
        if (at + 2 < block.size() && block[at + 2] >= L'1' && block[at + 2] <= L'9') return true;
    return false;
}
std::wstring assText(View raw, bool& vector) {
    std::wstring out;
    Next brace{raw, L'}'};
    for (size_t i = 0; i < raw.size(); ++i) {
        const wchar_t c = raw[i];
        if (c == L'{') {
            const auto close = brace(i);
            if (close != npos) {
                vector |= drawing(raw.substr(i, close - i));
                i = close;
                continue;
            }
        }
        if (c == L'\\' && i + 1 < raw.size() && View(L"Nnh").contains(raw[i + 1])) {
            out += raw[i + 1] == L'N' ? L'\n' : L' ';
            ++i;
            continue;
        }
        out += c;
    }
    return std::wstring(trimmed(out));
}
// SubStation Alpha: [Script Info] keys and [Events] Dialogue lines in the column order of the Format line.
void ass(const Model& m, Subs& subs) {
    enum { other, info, events } section = other;
    size_t start = 1, end = 2, text = 9, count = 10;
    std::wstring x, y;
    for (size_t i = 0; i < m.lines.size() && subs.cues.size() < maxCues; ++i) {
        const View line = trimmed(m.line(i));
        if (line.empty() || line.front() == L';') continue;
        if (line.front() == L'[') {
            const auto name = lowered(line);
            section = name.starts_with(L"[script info") ? info : name.starts_with(L"[events") ? events : other;
            continue;
        }
        const auto colon = line.find(L':');
        if (colon == npos) continue;
        const std::wstring key = lowered(trimmed(line.substr(0, colon)));
        const View value = trimmed(line.substr(colon + 1));
        if (section == info) {
            if (key == L"title") subs.title = value;
            else if (key == L"original script") subs.author = value;
            else if (key == L"playresx") x = value;
            else if (key == L"playresy") y = value;
        } else if (section == events && key == L"format") {
            const auto names = fieldsOf(value, 64);
            count = names.size();
            for (size_t k = 0; k < names.size(); ++k) {
                const auto name = lowered(trimmed(names[k]));
                if (name == L"start") start = k;
                else if (name == L"end") end = k;
                else if (name == L"text") text = k;
            }
        } else if (section == events && key == L"dialogue") {
            const auto fields = fieldsOf(value, count);
            if (std::max({start, end, text}) >= fields.size()) continue;
            Cue cue;
            size_t p = 0;
            const View from = trimmed(fields[start]), to = trimmed(fields[end]);
            if (!readClock(from, p, cue.start)) continue;
            p = 0;
            if (!readClock(to, p, cue.end)) continue;
            cue.end = std::max(cue.start, cue.end);
            bool vector = false;
            cue.text = assText(fields[text], vector);
            if (!vector && !cue.text.empty()) subs.cues.push_back(std::move(cue));
        }
    }
    if (!x.empty() && !y.empty()) subs.resolution = x + L"\u00d7" + y;
    std::ranges::stable_sort(subs.cues, {}, &Cue::start);
}

// {start}{end}text and [start][end]text: the numbers are frames (MicroDVD) or tenths of a second (MPL2).
bool pair(View line, wchar_t open, wchar_t close, uint64_t& a, uint64_t& b, View& rest) noexcept {
    if (line.empty() || line.front() != open) return false;
    const auto first = line.find(close);
    if (first == npos || first + 1 >= line.size() || line[first + 1] != open) return false;
    const auto second = line.find(close, first + 1);
    if (second == npos) return false;
    if (!number(line.substr(1, first - 1), a) || !number(line.substr(first + 2, second - first - 2), b)) return false;
    rest = line.substr(second + 1);
    return true;
}
std::wstring braces(View s) {
    std::wstring out;
    Next brace{s, L'}'};
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'{') {
            const auto close = brace(i);
            if (close != npos) { i = close; continue; }
        }
        out += s[i] == L'|' ? L'\n' : s[i];
    }
    if (out.starts_with(L'/')) out.erase(0, 1);
    return std::wstring(trimmed(out));
}
void frames(const Model& m, Subs& subs, bool microdvd) {
    double fps = 25;
    for (size_t i = 0; i < m.lines.size() && subs.cues.size() < maxCues; ++i) {
        uint64_t a{}, b{};
        View rest;
        if (!(microdvd ? pair(trimmed(m.line(i)), L'{', L'}', a, b, rest) : pair(trimmed(m.line(i)), L'[', L']', a, b, rest)))
            continue;
        if (microdvd && subs.cues.empty() && a == 1 && b == 1) {
            const std::wstring value(trimmed(rest));
            wchar_t* stop{};
            const double rate = std::wcstod(value.c_str(), &stop);
            if (stop != value.c_str() && rate >= 5 && rate <= 120) { fps = rate; continue; }
        }
        Cue cue;
        cue.start = std::min(static_cast<double>(a) / (microdvd ? fps : 10), maxSeconds);
        cue.end = std::max(cue.start, std::min(static_cast<double>(b) / (microdvd ? fps : 10), maxSeconds));
        cue.text = braces(rest);
        if (!cue.text.empty()) subs.cues.push_back(std::move(cue));
    }
}
// SubViewer: "hh:mm:ss.cc,hh:mm:ss.cc" followed by the text, [br] separating lines.
bool subviewer(View line, Cue& cue) noexcept {
    size_t p = 0;
    if (!readClock(line, p, cue.start) || p >= line.size() || line[p] != L',') return false;
    ++p;
    if (!readClock(line, p, cue.end)) return false;
    cue.end = std::max(cue.start, cue.end);
    return true;
}
void viewer(const Model& m, Subs& subs) {
    const size_t n = m.lines.size();
    for (size_t i = 0; i < n && subs.cues.size() < maxCues; ++i) {
        const View line = trimmed(m.line(i));
        if (startsWith(line, L"[title]")) subs.title = trimmed(line.substr(7));
        else if (startsWith(line, L"[author]")) subs.author = trimmed(line.substr(8));
        Cue cue;
        if (!subviewer(line, cue)) continue;
        size_t j = i + 1;
        while (j < n && !trimmed(m.line(j)).empty()) ++j;
        for (size_t k = i + 1; k < j; ++k) {
            const View piece = trimmed(m.line(k));
            if (!cue.text.empty()) cue.text += L'\n';
            for (size_t at = 0; at < piece.size(); ++at) {
                if (piece.substr(at, 4) == L"[br]") { cue.text += L'\n'; at += 3; }
                else cue.text += piece[at];
            }
        }
        if (!cue.text.empty()) subs.cues.push_back(std::move(cue));
        i = j;
    }
}
void legacy(const Model& m, Subs& subs) {
    View first;
    for (size_t i = 0; i < m.lines.size() && first.empty(); ++i) first = trimmed(m.line(i));
    uint64_t a{}, b{};
    View rest;
    Cue probe;
    if (pair(first, L'{', L'}', a, b, rest)) { subs.format = SubFormat::microdvd; frames(m, subs, true); }
    else if (pair(first, L'[', L']', a, b, rest)) { subs.format = SubFormat::mpl2; frames(m, subs, false); }
    else if (startsWith(first, L"[information]") || startsWith(first, L"[subtitle]") || subviewer(first, probe)) {
        subs.format = SubFormat::subviewer;
        viewer(m, subs);
    } else {
        subs.format = SubFormat::srt;
        blocks(m, subs);
    }
}

// Lyrics: [ti:] [ar:] [al:] [by:] [offset:] tags and [mm:ss.xx] lines, several stamps per line allowed.
// Old files write [mm:ss:xx]; the last colon then separates the hundredths.
bool lyricClock(View s, double& seconds) {
    std::wstring clock(s);
    const auto last = clock.rfind(L':');
    if (last != npos && clock.find(L':') != last && clock.find_first_of(L".,") == npos) clock[last] = L'.';
    size_t p = 0;
    return readClock(clock, p, seconds) && p == clock.size();
}
void lyrics(const Model& m, Subs& subs) {
    double offset = 0, length = 0;
    std::vector<std::pair<double, std::wstring>> lines;
    for (size_t i = 0; i < m.lines.size() && lines.size() < maxCues; ++i) {
        const View line = trimmed(m.line(i));
        std::vector<double> stamps;
        size_t p = 0;
        while (p < line.size() && line[p] == L'[') {
            const auto close = line.find(L']', p);
            if (close == npos) break;
            const View inside = line.substr(p + 1, close - p - 1);
            double seconds{};
            const auto colon = inside.find(L':');
            if (lyricClock(inside, seconds)) {
                stamps.push_back(seconds);
            } else if (stamps.empty() && colon != npos && colon > 0 && alpha(inside[0])) {
                const auto key = lowered(trimmed(inside.substr(0, colon)));
                const std::wstring value(trimmed(inside.substr(colon + 1)));
                if (key == L"ti") subs.title = value;
                else if (key == L"ar") subs.artist = value;
                else if (key == L"al") subs.album = value;
                else if (key == L"au" || key == L"by") { if (subs.author.empty()) subs.author = value; }
                else if (key == L"offset") offset = std::wcstod(value.c_str(), nullptr) / 1000;
                else if (key == L"length") { size_t r = 0; readClock(value, r, length); }
            } else break;
            p = close + 1;
            while (p < line.size() && blank(line[p])) ++p;
        }
        if (stamps.empty()) continue;
        // Enhanced lyrics carry <mm:ss.xx> word stamps inside the line.
        std::wstring text;
        for (size_t k = p; k < line.size(); ++k) {
            if (line[k] == L'<') {
                const auto close = line.find(L'>', k);
                size_t r = 0;
                double ignored{};
                if (close != npos && readClock(line.substr(k + 1, close - k - 1), r, ignored)) { k = close; continue; }
            }
            text += line[k];
        }
        text = std::wstring(trimmed(text));
        if (text.empty()) continue;
        for (const double stamp : stamps) lines.emplace_back(std::max(0., stamp - offset), text);
    }
    std::ranges::stable_sort(lines, {}, &std::pair<double, std::wstring>::first);
    for (auto& [time, text] : lines) subs.cues.push_back({time, time, 0, std::move(text)});
    subs.duration = std::max(length, lines.empty() ? 0. : subs.cues.back().start);
}

std::shared_ptr<const Subs> parse(const Model& m) {
    auto subs = std::make_shared<Subs>();
    const std::string& ext = m.extension;
    subs->ranges = true;
    if (ext == ".lrc") {
        subs->format = SubFormat::lrc;
        subs->ranges = false;
        lyrics(m, *subs);
    } else if (ext == ".ass" || ext == ".ssa") {
        subs->format = ext == ".ass" ? SubFormat::ass : SubFormat::ssa;
        ass(m, *subs);
    } else if (ext == ".sub") {
        legacy(m, *subs);
    } else {
        View first;
        for (size_t i = 0; i < m.lines.size() && first.empty(); ++i) first = trimmed(m.line(i));
        subs->format = ext == ".vtt" || startsWith(first, L"WEBVTT") ? SubFormat::vtt : SubFormat::srt;
        blocks(m, *subs);
    }
    if (subs->cues.empty()) return nullptr;
    uint32_t sequence = 0;
    for (auto& cue : subs->cues) {
        subs->duration = std::max({subs->duration, cue.end, cue.start});
        if (subs->format == SubFormat::ass || subs->format == SubFormat::ssa || subs->format == SubFormat::lrc ||
            !cue.number)
            cue.number = ++sequence;
    }
    return subs;
}

std::wstring clockText(double seconds, bool hours, int fraction, wchar_t separator) {
    const int scale = fraction == 3 ? 1000 : fraction == 2 ? 100 : 1;
    const auto ticks = static_cast<uint64_t>(std::llround(std::clamp(seconds, 0., maxSeconds) * scale));
    const uint64_t whole = ticks / scale, sub = ticks % scale;
    auto text = hours ? std::format(L"{:02}:{:02}:{:02}", whole / 3600, whole / 60 % 60, whole % 60)
                      : std::format(L"{:02}:{:02}", whole / 60, whole % 60);
    if (fraction) text += std::format(L"{}{:0{}}", separator, sub, fraction);
    return text;
}
std::wstring length(double seconds) {
    const auto whole = static_cast<uint64_t>(std::llround(std::clamp(seconds, 0., maxSeconds)));
    return whole >= 3600 ? std::format(L"{}:{:02}:{:02}", whole / 3600, whole / 60 % 60, whole % 60)
                         : std::format(L"{}:{:02}", whole / 60, whole % 60);
}
std::wstring_view formatName(SubFormat format) noexcept {
    switch (format) {
    case SubFormat::srt: return L"SubRip";
    case SubFormat::vtt: return L"WebVTT";
    case SubFormat::ass: return L"Advanced SubStation Alpha";
    case SubFormat::ssa: return L"SubStation Alpha";
    case SubFormat::microdvd: return L"MicroDVD";
    case SubFormat::mpl2: return L"MPL2";
    case SubFormat::subviewer: return L"SubViewer";
    case SubFormat::lrc: return L"LRC";
    }
    return {};
}
}

bool looksLikeSubtitles(View text) {
    size_t seen = 0;
    for (size_t pos = 0; pos < text.size() && seen < 60;) {
        const auto stop = text.find_first_of(L"\r\n", pos);
        const View line = trimmed(text.substr(pos, stop == npos ? npos : stop - pos));
        pos = stop == npos ? text.size() : stop + 1;
        if (line.empty()) continue;
        ++seen;
        Cue cue;
        uint64_t a{}, b{};
        View rest;
        if (timing(line, cue) || subviewer(line, cue) || pair(line, L'{', L'}', a, b, rest) ||
            pair(line, L'[', L']', a, b, rest) || startsWith(line, L"[script info]") ||
            startsWith(line, L"[information]") || startsWith(line, L"[subtitle]") || startsWith(line, L"dialogue:"))
            return true;
    }
    return false;
}

std::shared_ptr<const Subs> subsOf(const Model& model) {
    static constexpr std::string_view extensions[]{".srt", ".vtt", ".ass", ".ssa", ".sub", ".lrc"};
    if (!std::ranges::contains(extensions, std::string_view(model.extension))) return nullptr;
    std::scoped_lock lock(model.guard);
    if (!model.subsParsed) {
        model.subs = parse(model);
        model.subsParsed = true;
    }
    return model.subs;
}

std::wstring subsSummary(const Document& doc, const Subs& subs) {
    const size_t n = subs.cues.size();
    return std::format(L"{} {} | {}", n, doc.language.text(n == 1 ? L"cue" : L"cues"), length(subs.duration));
}

void subsDetails(const Document& doc, const Subs& subs, Properties& properties) {
    const auto label = [&](std::wstring_view english) { return std::wstring(doc.language.text(english)); };
    auto& d = properties.details;
    d.emplace_back(label(L"Subtitle format"), std::wstring(formatName(subs.format)));
    d.emplace_back(label(L"Cues"), std::to_wstring(subs.cues.size()));
    d.emplace_back(label(L"Total duration"), length(subs.duration));
    if (!subs.title.empty()) d.emplace_back(label(L"Title"), subs.title);
    if (!subs.artist.empty()) d.emplace_back(label(L"Artist"), subs.artist);
    if (!subs.album.empty()) d.emplace_back(label(L"Album"), subs.album);
    if (!subs.author.empty()) d.emplace_back(label(L"Author"), subs.author);
    if (!subs.resolution.empty()) d.emplace_back(label(L"Resolution"), subs.resolution);
}

Result<PreviewPage> subsPage(const Document& doc, const Model& model, const Subs& subs, UINT side, size_t first,
                             bool preview) {
    Sheet sheet(pageOf(doc, side, preview), preview, doc.language);
    const float edge = sheet.edge, step = sheet.step, margin = sheet.margin, font = sheet.font;
    const float advance = font * .55f;
    float top = margin;
    if (preview) {
        auto headline = std::format(L"{} | {}", subs.title.empty() ? std::wstring(formatName(subs.format)) : subs.title,
                                    subsSummary(doc, subs));
        if (model.truncated) headline += L" | " + std::wstring(doc.language.text(L"First 2 MiB shown"));
        top = sheet.banner(headline) + margin * .6f;
    }
    const float bottom = preview ? sheet.height : sheet.height - step;
    const size_t total = subs.cues.size(), capacity = sheet.rows(top, bottom, preview);
    first = preview ? std::min(first, total > capacity ? total - capacity : 0) : 0;
    const size_t count = std::min(capacity, total - first);
    const bool hours = subs.duration >= 3600 || !(subs.format == SubFormat::vtt || subs.format == SubFormat::lrc);
    const int fraction = subs.format == SubFormat::ass || subs.format == SubFormat::ssa ||
                         subs.format == SubFormat::subviewer || subs.format == SubFormat::lrc ? 2 : 3;
    const wchar_t separator = subs.format == SubFormat::srt ? L',' : L'.';
    const size_t digits = digitsOf(subs.cues.back().number);
    const size_t clock = hours ? 8 : 5;
    const size_t fine = clock + 1 + static_cast<size_t>(fraction);
    // Widest time column that still leaves room for the text.
    const auto room = [&](size_t chars) {
        return (static_cast<float>(digits + chars) + 4.5f + 12) * advance <= edge - margin * 2;
    };
    int level = 0;
    if (!preview) level = 1;
    else if (room(subs.ranges ? fine * 2 + 3 : fine)) level = 3;
    else if (room(subs.ranges ? clock * 2 + 3 : clock)) level = 2;
    else if (room(clock)) level = 1;
    const auto stamp = [&](const Cue& cue) {
        const bool fine3 = level == 3;
        const auto at = [&](double seconds) { return clockText(seconds, hours, fine3 ? fraction : 0, separator); };
        return subs.ranges && level >= 2 ? at(cue.start) + L" \u2192 " + at(cue.end) : at(cue.start);
    };
    const size_t stampChars = level == 0 ? 0 : stamp(subs.cues[first]).size();
    std::wstring line;
    for (size_t i = 0; i < count; ++i) {
        const Cue& cue = subs.cues[first + i];
        const float y = top + static_cast<float>(i) * step;
        float x = margin;
        if (preview) {
            sheet.print.draw(std::to_wstring(cue.number), x, y, static_cast<float>(digits) * advance, step,
                             Typesetter::faint, {}, true);
            x += (static_cast<float>(digits) + 1.5f) * advance;
        }
        if (level) {
            sheet.print.draw(stamp(cue), x, y, static_cast<float>(stampChars) * advance + margin, step, Typesetter::faint);
            x += (static_cast<float>(stampChars) + 1.5f) * advance;
        }
        line = cue.text;
        for (auto at = line.find(L'\n'); at != npos; at = line.find(L'\n')) line.replace(at, 1, L" / ");
        sheet.print.draw(line, x, y, edge - x - margin, step, Typesetter::plain, {}, false, true);
    }
    if (!preview) sheet.print.extension_badge(doc.extension, edge, bottom, font, step, margin);
    return PreviewPage{sheet.canvas.finish(), first, count, total > count ? total : 0};
}
}
