#include "media_reader.h"
#include "groups.h"
#include <cmath>

// Audio and video container parsers, part 1: detection, text helpers and the audio formats (MP3, FLAC, Ogg, WAV, AIFF).
// None of them decodes anything; they read the headers and tags a file states about itself.
namespace eve::media {
namespace {
constexpr std::string_view genres[]{
    "Blues", "Classic Rock", "Country", "Dance", "Disco", "Funk", "Grunge", "Hip-Hop", "Jazz", "Metal", "New Age", "Oldies",
    "Other", "Pop", "R&B", "Rap", "Reggae", "Rock", "Techno", "Industrial", "Alternative", "Ska", "Death Metal", "Pranks",
    "Soundtrack", "Euro-Techno", "Ambient", "Trip-Hop", "Vocal", "Jazz+Funk", "Fusion", "Trance", "Classical", "Instrumental",
    "Acid", "House", "Game", "Sound Clip", "Gospel", "Noise", "Alternative Rock", "Bass", "Soul", "Punk", "Space", "Meditative",
    "Instrumental Pop", "Instrumental Rock", "Ethnic", "Gothic", "Darkwave", "Techno-Industrial", "Electronic", "Pop-Folk",
    "Eurodance", "Dream", "Southern Rock", "Comedy", "Cult", "Gangsta", "Top 40", "Christian Rap", "Pop/Funk", "Jungle",
    "Native American", "Cabaret", "New Wave", "Psychedelic", "Rave", "Showtunes", "Trailer", "Lo-Fi", "Tribal", "Acid Punk",
    "Acid Jazz", "Polka", "Retro", "Musical", "Rock & Roll", "Hard Rock"};

std::string appendUtf8(std::string out, char32_t c) {
    if (c < 0x80) out += static_cast<char>(c);
    else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
    return out;
}

// ---- ID3 ----------------------------------------------------------------------------------------------------------
uint32_t syncsafe(Bytes b) noexcept {
    uint32_t n = 0;
    for (size_t i = 0; i < 4 && i < b.size(); ++i) n = (n << 7) | (std::to_integer<unsigned>(b[i]) & 0x7F);
    return n;
}
// Length of the ID3v2 tag that starts the data (header and footer included); 0 when there is none.
size_t id3Length(Bytes head) noexcept {
    if (head.size() < 10 || !startsWith(head, "ID3") || std::to_integer<unsigned>(head[3]) == 0xFF) return 0;
    const auto flags = std::to_integer<unsigned>(head[5]);
    return 10 + static_cast<size_t>(syncsafe(head.subspan(6, 4))) + ((flags & 0x10) ? 10 : 0);
}
std::string decodeText(unsigned encoding, Bytes b) {
    switch (encoding) {
    case 1:
        if (b.size() >= 2 && std::to_integer<unsigned>(b[0]) == 0xFE && std::to_integer<unsigned>(b[1]) == 0xFF) return fromUtf16(b.subspan(2), true);
        if (b.size() >= 2 && std::to_integer<unsigned>(b[0]) == 0xFF && std::to_integer<unsigned>(b[1]) == 0xFE) return fromUtf16(b.subspan(2), false);
        return fromUtf16(b, false);
    case 2: return fromUtf16(b, true);
    default: {
        // Several values are separated by NULs; a lone trailing NUL is padding.
        std::string text(view(b));
        while (!text.empty() && text.back() == '\0') text.pop_back();
        for (auto& c : text) if (c == '\0') c = ';';
        return encoding == 3 ? clean(text) : fromLatin1(text);
    }
    }
}
// Splits at the terminator of the text encoding: the text, and what follows it.
std::pair<Bytes, Bytes> terminated(unsigned encoding, Bytes b) noexcept {
    const bool wide = encoding == 1 || encoding == 2;
    for (size_t i = 0; i + (wide ? 1 : 0) < b.size(); i += wide ? 2 : 1) {
        if (std::to_integer<unsigned>(b[i]) == 0 && (!wide || std::to_integer<unsigned>(b[i + 1]) == 0))
            return {b.first(i), b.subspan(i + (wide ? 2 : 1))};
    }
    return {b, {}};
}
std::string textFrame(Bytes body) {
    if (body.empty()) return {};
    return clean(decodeText(std::to_integer<unsigned>(body[0]), body.subspan(1)));
}
std::string genreOf(std::string text) {
    // "(17)", "17" and "(17)Rock" name an ID3v1 genre by number.
    std::string_view s = text;
    if (s.starts_with('(')) {
        const auto end = s.find(')');
        if (end != s.npos && end + 1 < s.size() && s[end + 1] != '(') return std::string(s.substr(end + 1));
        s = s.substr(1, end == s.npos ? s.npos : end - 1);
    }
    if (!s.empty() && s.size() <= 3 && std::ranges::all_of(s, [](char c) { return c >= '0' && c <= '9'; })) {
        const auto n = static_cast<size_t>(std::stoul(std::string(s)));
        return n < std::size(genres) ? std::string(genres[n]) : std::string();
    }
    return text;
}
void id3v2(Bytes tag, Facts& facts) {
    if (tag.size() < 10) return;
    const auto version = std::to_integer<unsigned>(tag[3]);
    const auto flags = std::to_integer<unsigned>(tag[5]);
    Buffer unsynchronised;
    const size_t footer = (flags & 0x10) && tag.size() >= 20 ? 10 : 0;
    Bytes body = tag.subspan(10, tag.size() - 10 - footer);
    if ((flags & 0x80) && version < 4) {   // the whole tag was unsynchronised: FF 00 stands for FF
        for (size_t i = 0; i < body.size(); ++i) {
            unsynchronised.push_back(body[i]);
            if (std::to_integer<unsigned>(body[i]) == 0xFF && i + 1 < body.size() && std::to_integer<unsigned>(body[i + 1]) == 0) ++i;
        }
        body = unsynchronised;
    }
    Reader r(body);
    if (flags & 0x40) {   // extended header: its size excludes itself in v2.3 and includes itself in v2.4
        const auto n = version == 4 ? syncsafe(r.take(4)) : r.be32() + 4u;
        r.seek(n);
    }
    const size_t idLength = version == 2 ? 3 : 4;
    std::optional<std::pair<unsigned, Buffer>> picture;
    while (r.left() > idLength + (version == 2 ? 3u : 6u) && !r.bad()) {
        const auto id = std::string(r.text(idLength));
        if (id[0] == '\0') break;
        const uint32_t size = version == 2 ? r.be24() : version == 4 ? syncsafe(r.take(4)) : r.be32();
        unsigned frameFlags = 0;
        if (version != 2) frameFlags = r.be16();
        const auto content = r.take(size);
        if (r.bad()) break;
        Bytes frame = content;
        Buffer inflated;
        // Per-frame unsynchronisation (v2.4 flag 0x0002) and the data-length indicator (0x0001) are rare; they are undone.
        if (version == 4 && (frameFlags & 0x0001) && frame.size() >= 4) frame = frame.subspan(4);
        if (version == 4 && (frameFlags & 0x0002)) {
            for (size_t i = 0; i < frame.size(); ++i) {
                inflated.push_back(frame[i]);
                if (std::to_integer<unsigned>(frame[i]) == 0xFF && i + 1 < frame.size() && std::to_integer<unsigned>(frame[i + 1]) == 0) ++i;
            }
            frame = inflated;
        }
        if (version != 2 && (frameFlags & (version == 4 ? 0x000C : 0x00C0))) continue;   // compressed or encrypted
        const auto is = [&](std::string_view v4, std::string_view v2) { return id == (version == 2 ? v2 : v4); };
        auto& t = facts.tags;
        if (is("TIT2", "TT2")) t.title = textFrame(frame);
        else if (is("TPE1", "TP1")) t.artist = textFrame(frame);
        else if (is("TALB", "TAL")) t.album = textFrame(frame);
        else if (is("TPE2", "TP2")) t.albumArtist = textFrame(frame);
        else if (is("TCOM", "TCM")) t.composer = textFrame(frame);
        else if (is("TCON", "TCO")) t.genre = genreOf(textFrame(frame));
        else if (is("TRCK", "TRK")) t.track = textFrame(frame);
        else if (is("TYER", "TYE") || is("TDRC", "TDR")) { if (t.year.empty()) t.year = textFrame(frame).substr(0, 4); }
        else if (is("COMM", "COM")) {
            if (frame.size() > 4) {
                const auto encoding = std::to_integer<unsigned>(frame[0]);
                const auto [description, text] = terminated(encoding, frame.subspan(4));
                if (t.comment.empty()) t.comment = clean(decodeText(encoding, text), 300);
            }
        } else if (is("TLEN", "TLE")) {
            const auto ms = std::atof(textFrame(frame).c_str());
            if (ms > 0 && facts.duration == 0) facts.duration = ms / 1000.0;
        } else if (is("APIC", "PIC") && frame.size() > 6) {
            const auto encoding = std::to_integer<unsigned>(frame[0]);
            Bytes rest = frame.subspan(1);
            if (version == 2) rest = rest.size() > 3 ? rest.subspan(3) : Bytes{};
            else rest = terminated(0, rest).second;
            if (rest.empty()) continue;
            const auto kind = std::to_integer<unsigned>(rest[0]);
            const auto data = terminated(encoding, rest.subspan(1)).second;
            if (data.size() < 16 || data.size() > Limits::cover) continue;
            if (!picture || (kind == 3 && picture->first != 3)) picture = {kind, Buffer(data.begin(), data.end())};
        }
    }
    if (picture) facts.cover = std::move(picture->second);
}
void id3v1(Bytes last, Facts& facts) {
    if (last.size() != 128 || !startsWith(last, "TAG")) return;
    const auto field = [&](size_t at, size_t n) { return clean(fromLatin1(view(last.subspan(at, n)).substr(0, view(last.subspan(at, n)).find('\0')))); };
    auto& t = facts.tags;
    if (t.title.empty()) t.title = field(3, 30);
    if (t.artist.empty()) t.artist = field(33, 30);
    if (t.album.empty()) t.album = field(63, 30);
    if (t.year.empty()) t.year = field(93, 4);
    if (std::to_integer<unsigned>(last[125]) == 0 && std::to_integer<unsigned>(last[126]) != 0 && t.track.empty())
        t.track = digits(std::to_integer<unsigned>(last[126]));
    if (t.comment.empty()) t.comment = field(97, std::to_integer<unsigned>(last[125]) == 0 ? 28 : 30);
    if (t.genre.empty() && std::to_integer<unsigned>(last[127]) < std::size(genres)) t.genre = std::string(genres[std::to_integer<unsigned>(last[127])]);
}

// ---- MPEG audio ---------------------------------------------------------------------------------------------------
struct Frame {
    unsigned version{}, layer{}, bitrate{}, sampleRate{}, channels{}, samples{}, length{};
    bool protectedBits{};
};
// A frame header at `at`, or none when the four bytes are not one.
std::optional<Frame> frameAt(Bytes b, size_t at) noexcept {
    if (at + 4 > b.size()) return std::nullopt;
    const auto b0 = std::to_integer<unsigned>(b[at]), b1 = std::to_integer<unsigned>(b[at + 1]),
               b2 = std::to_integer<unsigned>(b[at + 2]), b3 = std::to_integer<unsigned>(b[at + 3]);
    if (b0 != 0xFF || (b1 & 0xE0) != 0xE0) return std::nullopt;
    const unsigned versionId = (b1 >> 3) & 3, layerId = (b1 >> 1) & 3, bitrateIndex = b2 >> 4, rateIndex = (b2 >> 2) & 3;
    if (versionId == 1 || layerId == 0 || bitrateIndex == 0 || bitrateIndex == 15 || rateIndex == 3) return std::nullopt;
    static constexpr unsigned v1[3][15]{{0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448},
                                        {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384},
                                        {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320}};
    static constexpr unsigned v2[2][15]{{0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256},
                                        {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}};
    static constexpr unsigned rates[3][3]{{44100, 48000, 32000}, {22050, 24000, 16000}, {11025, 12000, 8000}};
    Frame f;
    f.version = versionId == 3 ? 1 : 2;
    f.layer = 4 - layerId;
    f.bitrate = (f.version == 1 ? v1[f.layer - 1][bitrateIndex] : v2[f.layer == 1 ? 0 : 1][bitrateIndex]) * 1000u;
    f.sampleRate = rates[versionId == 3 ? 0 : versionId == 2 ? 1 : 2][rateIndex];
    f.channels = (b3 >> 6) == 3 ? 1 : 2;
    f.protectedBits = (b1 & 1) == 0;
    f.samples = f.layer == 1 ? 384 : (f.layer == 3 && f.version == 2) ? 576 : 1152;
    const unsigned padding = (b2 >> 1) & 1;
    f.length = f.layer == 1 ? (12 * f.bitrate / f.sampleRate + padding) * 4
                            : (f.layer == 3 && f.version == 2 ? 72 : 144) * f.bitrate / f.sampleRate + padding;
    if (f.length < 4) return std::nullopt;
    return f;
}

// ---- Ogg ----------------------------------------------------------------------------------------------------------
void vorbisComments(Reader r, Facts& facts) {
    const auto vendor = r.le32();
    r.skip(vendor);
    const auto count = r.le32();
    auto& t = facts.tags;
    for (uint32_t i = 0; i < count && i < 512 && !r.bad(); ++i) {
        const auto length = r.le32();
        const auto entry = r.text(length);
        if (r.bad()) break;
        const auto eq = entry.find('=');
        if (eq == entry.npos) continue;
        std::string key(entry.substr(0, eq));
        for (auto& c : key) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
        const auto value = entry.substr(eq + 1);
        if (key == "TITLE") t.title = clean(value);
        else if (key == "ARTIST") t.artist = clean(value);
        else if (key == "ALBUM") t.album = clean(value);
        else if (key == "ALBUMARTIST") t.albumArtist = clean(value);
        else if (key == "COMPOSER") t.composer = clean(value);
        else if (key == "GENRE") t.genre = clean(value);
        else if (key == "DATE" || key == "YEAR") t.year = clean(value.substr(0, 4));
        else if (key == "TRACKNUMBER") t.track = clean(value);
        else if (key == "COMMENT" || key == "DESCRIPTION") { if (t.comment.empty()) t.comment = clean(value, 300); }
        else if (key == "METADATA_BLOCK_PICTURE" && facts.cover.empty()) {
            // A FLAC picture block in base64: type, media type, description, size, colours, data.
            const auto raw = fromBase64(value);
            Reader p(bytesOf(raw));
            p.be32();
            p.skip(p.be32());
            p.skip(p.be32());
            p.skip(16);
            const auto size = p.be32();
            const auto data = p.take(size);
            if (!p.bad() && size >= 16 && size <= Limits::cover) facts.cover.assign(data.begin(), data.end());
        }
    }
}
}

// ---- text helpers -------------------------------------------------------------------------------------------------
std::string fromLatin1(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const unsigned char c : s) out = appendUtf8(std::move(out), c);
    return clean(out);
}
std::string fromUtf16(Bytes b, bool bigEndian) {
    std::string out;
    for (size_t i = 0; i + 1 < b.size(); i += 2) {
        const auto lo = std::to_integer<unsigned>(b[i + (bigEndian ? 1 : 0)]), hi = std::to_integer<unsigned>(b[i + (bigEndian ? 0 : 1)]);
        char32_t c = static_cast<char32_t>(hi << 8 | lo);
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < b.size()) {
            const auto lo2 = std::to_integer<unsigned>(b[i + 2 + (bigEndian ? 1 : 0)]), hi2 = std::to_integer<unsigned>(b[i + 2 + (bigEndian ? 0 : 1)]);
            const char32_t d = static_cast<char32_t>(hi2 << 8 | lo2);
            if (d >= 0xDC00 && d < 0xE000) {
                c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00);
                i += 2;
            }
        }
        if (c == 0) break;
        out = appendUtf8(std::move(out), c);
        if (out.size() > 4096) break;
    }
    return clean(out);
}
std::string clean(std::string_view s, size_t limit) {
    std::string out;
    out.reserve(std::min(s.size(), limit));
    for (const char c : s) {
        if (static_cast<unsigned char>(c) < 0x20 && c != '\t') { if (c == '\n' || c == '\r') out += ' '; continue; }
        out += c == '\t' ? ' ' : c;
    }
    const auto first = out.find_first_not_of(' ');
    if (first == out.npos) return {};
    out = out.substr(first, out.find_last_not_of(' ') - first + 1);
    if (out.size() > limit) {
        out.resize(limit);
        while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();   // not inside a character
        if (!out.empty() && static_cast<unsigned char>(out.back()) >= 0xC0) out.pop_back();
    }
    return out;
}
std::string fromBase64(std::string_view s) {
    std::string out;
    out.reserve(s.size() * 3 / 4);
    uint32_t bits = 0;
    int count = 0;
    for (const char c : s) {
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+' || c == '-') v = 62;
        else if (c == '/' || c == '_') v = 63;
        else continue;
        bits = (bits << 6) | static_cast<uint32_t>(v);
        if (++count == 4) {
            out += static_cast<char>(bits >> 16);
            out += static_cast<char>(bits >> 8);
            out += static_cast<char>(bits);
            bits = 0;
            count = 0;
        }
    }
    if (count == 3) {
        out += static_cast<char>(bits >> 10);
        out += static_cast<char>(bits >> 2);
    } else if (count == 2) {
        out += static_cast<char>(bits >> 4);
    }
    return out;
}
std::string digits(uint64_t n) { return std::to_string(n); }
std::string audioTagName(unsigned tag) {
    switch (tag) {
    case 1: return "PCM";
    case 3: return "PCM (float)";
    case 2: case 0x11: return "ADPCM";
    case 6: return "A-law";
    case 7: return "\xCE\xBC-law";
    case 0x50: return "MP2";
    case 0x55: return "MP3";
    case 0x160: case 0x161: case 0x162: case 0x163: return "WMA";
    case 0xFF: case 0x1610: case 0xA106: return "AAC";
    case 0x2000: return "Dolby Digital";
    case 0x2001: return "DTS";
    case 0xF1AC: return "FLAC";
    default: return "Audio format " + digits(tag);
    }
}
std::string videoFourccName(std::string_view fourcc) {
    std::string f(fourcc);
    for (auto& c : f) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
    static constexpr std::pair<std::string_view, std::string_view> names[]{
        {"H264", "H.264"}, {"X264", "H.264"}, {"AVC1", "H.264"}, {"HEVC", "H.265 (HEVC)"}, {"HVC1", "H.265 (HEVC)"},
        {"XVID", "MPEG-4"}, {"DIVX", "MPEG-4"}, {"DX50", "MPEG-4"}, {"FMP4", "MPEG-4"}, {"MP4V", "MPEG-4"}, {"DIV3", "MPEG-4 v3"},
        {"MP43", "MPEG-4 v3"}, {"MPG4", "MPEG-4 v1"}, {"MJPG", "Motion JPEG"}, {"WMV1", "Windows Media Video"},
        {"WMV2", "Windows Media Video"}, {"WMV3", "Windows Media Video"}, {"WVC1", "VC-1"}, {"WMVA", "VC-1"},
        {"VP80", "VP8"}, {"VP90", "VP9"}, {"DVSD", "DV"}, {"DVC ", "DV"}, {"MPEG", "MPEG"}, {"MPG2", "MPEG-2"}, {"CVID", "Cinepak"},
        {"I420", "Uncompressed"}, {"YUY2", "Uncompressed"}, {"RGB ", "Uncompressed"}};
    for (const auto& [code, name] : names) if (f == code) return std::string(name);
    return clean(fourcc);
}
Buffer readAt(const IByteStream& stream, uint64_t offset, size_t limit) {
    const auto n = stream.size();
    if (offset >= n || !limit) return {};
    auto bytes = stream.read(offset, static_cast<size_t>(std::min<uint64_t>(limit, n - offset)));
    return bytes ? std::move(*bytes) : Buffer{};
}
std::wstring clock(double seconds) {
    if (!(seconds >= 0) || seconds > 1e9) seconds = 0;
    const auto total = static_cast<uint64_t>(seconds);
    const auto h = total / 3600, m = total / 60 % 60, s = total % 60;
    return h ? std::format(L"{}:{:02}:{:02}", h, m, s) : std::format(L"{}:{:02}", m, s);
}

// ---- MP3 ----------------------------------------------------------------------------------------------------------
void mp3(const IByteStream& stream, Facts& facts) {
    facts.container = "MP3";
    facts.audio = true;
    facts.audioCodec = "MP3";
    uint64_t audioStart = 0;
    if (const auto header = readAt(stream, 0, 10); id3Length(header)) {
        const auto length = std::min<size_t>(id3Length(header), Limits::cover + MiB);
        const auto tag = readAt(stream, 0, length);
        id3v2(tag, facts);
        audioStart = id3Length(header);
    }
    const auto head = readAt(stream, audioStart, 64 * 1024);
    size_t at = 0;
    std::optional<Frame> first;
    for (; at + 4 < head.size() && at < 32 * 1024; ++at) {
        const auto f = frameAt(head, at);
        if (!f) continue;
        // A real frame is followed by another one (or by the end of the data).
        if (at + f->length + 4 <= head.size() && !frameAt(head, at + f->length)) continue;
        first = f;
        break;
    }
    const uint64_t total = stream.size();
    if (first) {
        facts.sampleRate = first->sampleRate;
        facts.channels = first->channels;
        uint64_t audioBytes = total > audioStart + at ? total - audioStart - at : 0;
        if (total >= 128) {
            if (const auto tail = readAt(stream, total - 128, 128); startsWith(tail, "TAG")) {
                id3v1(tail, facts);
                audioBytes = audioBytes > 128 ? audioBytes - 128 : 0;
            }
        }
        const size_t side = first->version == 1 ? (first->channels == 1 ? 17 : 32) : (first->channels == 1 ? 9 : 17);
        const size_t xing = at + 4 + (first->protectedBits ? 2 : 0) + side;
        uint64_t frames = 0;
        if (xing + 16 <= head.size() && (startsWith(head, "Xing", xing) || startsWith(head, "Info", xing))) {
            Reader r(head, xing + 4);
            const auto flags = r.be32();
            if (flags & 1) frames = r.be32();
            if (flags & 2) audioBytes = r.be32();
            facts.container = startsWith(head, "Xing", xing) ? "MP3 (variable bitrate)" : "MP3";
        } else if (at + 36 + 18 <= head.size() && startsWith(head, "VBRI", at + 36)) {
            Reader r(head, at + 36 + 10);
            audioBytes = r.be32();
            frames = r.be32();
            facts.container = "MP3 (variable bitrate)";
        }
        if (frames) facts.duration = static_cast<double>(frames) * first->samples / first->sampleRate;
        else if (facts.duration == 0) facts.duration = static_cast<double>(audioBytes) * 8.0 / first->bitrate;
        if (facts.duration > 0) facts.bitrate = static_cast<uint64_t>(static_cast<double>(audioBytes) * 8.0 / facts.duration);
        if (first->layer != 3) {
            facts.audioCodec = first->layer == 2 ? "MP2" : "MP1";
            facts.container = facts.audioCodec;
        }
    } else if (total >= 128) {
        if (const auto tail = readAt(stream, total - 128, 128); startsWith(tail, "TAG")) id3v1(tail, facts);
    }
}

// ---- FLAC ---------------------------------------------------------------------------------------------------------
void flac(const IByteStream& stream, Facts& facts) {
    facts.container = "FLAC";
    facts.audio = true;
    facts.audioCodec = "FLAC";
    uint64_t at = 0;
    if (const auto header = readAt(stream, 0, 10); id3Length(header)) at = id3Length(header);
    if (!startsWith(readAt(stream, at, 4), "fLaC")) return;
    at += 4;
    uint64_t totalSamples = 0;
    for (int block = 0; block < 128; ++block) {
        const auto header = readAt(stream, at, 4);
        if (header.size() != 4) break;
        const auto last = std::to_integer<unsigned>(header[0]) & 0x80;
        const auto type = std::to_integer<unsigned>(header[0]) & 0x7F;
        Reader h(header, 1);
        const size_t length = h.be24();
        at += 4;
        if (type == 0 && length >= 18) {   // STREAMINFO
            const auto info = readAt(stream, at, 34);
            Reader r(info, 10);
            const auto packed = r.be64();
            facts.sampleRate = static_cast<uint32_t>(packed >> 44);
            facts.channels = static_cast<uint32_t>(((packed >> 41) & 7) + 1);
            facts.bitsPerSample = static_cast<uint32_t>(((packed >> 36) & 31) + 1);
            totalSamples = packed & 0xFFFFFFFFFull;
        } else if (type == 4 && length <= MiB) {   // VORBIS_COMMENT
            vorbisComments(Reader(readAt(stream, at, length)), facts);
        } else if (type == 6 && length <= Limits::cover + 4096 && facts.cover.empty()) {   // PICTURE
            const auto body = readAt(stream, at, length);
            Reader r(body);
            const auto kind = r.be32();
            r.skip(r.be32());
            r.skip(r.be32());
            r.skip(16);
            const auto size = r.be32();
            const auto data = r.take(size);
            if (!r.bad() && size >= 16 && (kind == 3 || facts.cover.empty())) facts.cover.assign(data.begin(), data.end());
        }
        at += length;
        if (last) break;
    }
    if (facts.sampleRate && totalSamples) {
        facts.duration = static_cast<double>(totalSamples) / facts.sampleRate;
        facts.bitrate = static_cast<uint64_t>(static_cast<double>(stream.size()) * 8.0 / facts.duration);
    }
}

// ---- Ogg ----------------------------------------------------------------------------------------------------------
void ogg(const IByteStream& stream, Facts& facts) {
    facts.container = "Ogg";
    const auto head = readAt(stream, 0, Limits::head);
    enum class Codec { unknown, vorbis, opus, flac, theora, speex };
    struct Logical {
        uint32_t serial{};
        Codec codec{Codec::unknown};
        unsigned preSkip{}, shift{};
        double rate{};    // granule positions per second: samples, or frames for a video
        int64_t last{};   // the granule position of its last page
    };
    std::vector<Logical> streams;
    uint32_t nominal = 0;
    // The first packet of a logical stream names its codec. The first stream decides what the file is; a second one (the
    // sound of a Theora video) only adds what the first lacks.
    const auto identify = [&](Bytes p, Logical& s) {
        Reader id(p);
        if (startsWith(p, "\x01vorbis")) {
            id.skip(11);
            const auto channels = id.u8();
            const auto rate = id.le32();
            id.skip(4);
            const auto bitrate = id.le32();
            s.codec = Codec::vorbis;
            s.rate = rate;
            if (facts.audioCodec.empty()) {
                facts.audioCodec = "Vorbis";
                facts.channels = channels;
                facts.sampleRate = rate;
                nominal = bitrate;
            }
        } else if (startsWith(p, "OpusHead")) {
            id.skip(9);
            const auto channels = id.u8();
            s.preSkip = id.le16();
            s.codec = Codec::opus;
            s.rate = 48000;
            if (facts.audioCodec.empty()) {
                facts.audioCodec = "Opus";
                facts.channels = channels;
                // The header only records the rate of the source; Opus always decodes at 48 kHz, which players state.
                facts.sampleRate = 48000;
            }
        } else if (startsWith(p, "\x7f" "FLAC")) {
            id.skip(27);
            const auto packed = id.be64();
            s.codec = Codec::flac;
            s.rate = static_cast<double>(packed >> 44);
            if (facts.audioCodec.empty()) {
                facts.audioCodec = "FLAC";
                facts.sampleRate = static_cast<uint32_t>(packed >> 44);
                facts.channels = static_cast<uint32_t>(((packed >> 41) & 7) + 1);
            }
        } else if (startsWith(p, "\x80theora")) {
            id.skip(14);
            const auto width = id.be24(), height = id.be24();
            id.skip(2);
            const auto numerator = id.be32(), denominator = id.be32();
            id.skip(10);   // pixel aspect ratio, colour space, nominal bit rate
            s.codec = Codec::theora;
            s.shift = (id.be16() >> 5) & 31u;
            if (denominator) s.rate = static_cast<double>(numerator) / denominator;
            if (facts.videoCodec.empty()) {
                facts.videoCodec = "Theora";
                facts.width = width;
                facts.height = height;
                facts.frameRate = s.rate;
            }
        } else if (startsWith(p, "Speex   ")) {
            id.skip(36);
            const auto rate = id.le32();
            id.skip(8);
            const auto channels = id.le32();
            s.codec = Codec::speex;
            s.rate = rate;
            if (facts.audioCodec.empty()) {
                facts.audioCodec = "Speex";
                facts.sampleRate = rate;
                facts.channels = channels;
            }
        }
    };
    Reader r(head);
    Buffer packet;
    bool commented = false;
    for (int page = 0; page < 96 && r.left() > 27 && !commented; ++page) {
        if (r.text(4) != "OggS") break;
        r.skip(1);   // version
        const auto type = r.u8();
        r.skip(8);   // granule position
        const auto serial = r.le32();
        r.skip(8);   // sequence number, checksum
        const auto lacing = r.take(r.u8());
        size_t size = 0;
        for (const auto lace : lacing) size += std::to_integer<size_t>(lace);
        const auto body = r.take(size);
        if (r.bad()) break;
        if (type & 2) {   // the first page of a logical stream holds its identification packet alone
            if (streams.size() < 4 && (streams.empty() || streams.front().codec != Codec::unknown)) {
                Logical s;
                s.serial = serial;
                identify(body, s);
                streams.push_back(s);
            }
            continue;
        }
        if (streams.empty() || serial != streams.front().serial) continue;
        size_t at = 0;
        for (const auto lace : lacing) {
            const auto n = std::to_integer<size_t>(lace);
            packet.insert(packet.end(), body.begin() + static_cast<ptrdiff_t>(at), body.begin() + static_cast<ptrdiff_t>(at + n));
            at += n;
            if (packet.size() > Limits::head) return;
            if (n == 255) continue;
            // The second packet of the first stream is its comment header.
            const Bytes p = packet;
            switch (streams.front().codec) {
            case Codec::vorbis: if (startsWith(p, "\x03vorbis")) vorbisComments(Reader(p, 7), facts); break;
            case Codec::opus: if (startsWith(p, "OpusTags")) vorbisComments(Reader(p, 8), facts); break;
            case Codec::theora: if (startsWith(p, "\x81theora")) vorbisComments(Reader(p, 7), facts); break;
            case Codec::speex: vorbisComments(Reader(p), facts); break;
            case Codec::flac: if (p.size() > 4) vorbisComments(Reader(p, 4), facts); break;
            case Codec::unknown: break;
            }
            commented = true;
            break;
        }
    }
    if (streams.empty() || streams.front().codec == Codec::unknown) return;
    facts.video = !facts.videoCodec.empty();
    facts.audio = !facts.audioCodec.empty();
    // The duration is the granule position of the last page of a stream (the longest one, for a video with sound).
    const auto total = stream.size();
    const auto tail = readAt(stream, total > 65536 ? total - 65536 : 0, 65536);
    size_t found = 0;
    for (size_t i = tail.size() >= 27 ? tail.size() - 27 : 0; found < streams.size(); --i) {
        if (startsWith(tail, "OggS", i) && std::to_integer<unsigned>(tail[i + 4]) == 0) {
            Reader g(tail, i + 6);
            const auto granule = static_cast<int64_t>(g.le64());
            const auto serial = g.le32();
            for (auto& s : streams)
                if (s.serial == serial && s.last == 0 && granule > 0) {
                    s.last = granule;
                    ++found;
                }
        }
        if (i == 0) break;
    }
    double duration = 0;
    for (const auto& s : streams) {
        if (s.last <= 0 || s.rate <= 0) continue;
        double units = static_cast<double>(s.last);
        if (s.codec == Codec::opus) units -= s.preSkip;
        // A Theora granule position counts the frames up to the last key frame in its high bits and the frames since in
        // its low bits.
        else if (s.codec == Codec::theora) units = static_cast<double>((s.last >> s.shift) + (s.last & ((int64_t{1} << s.shift) - 1)));
        if (units > 0) duration = std::max(duration, units / s.rate);
    }
    facts.duration = duration;
    if (facts.duration > 0) facts.bitrate = static_cast<uint64_t>(static_cast<double>(total) * 8.0 / facts.duration);
    else if (nominal) facts.bitrate = nominal;
}

// ---- WAV and AIFF -------------------------------------------------------------------------------------------------
void wav(const IByteStream& stream, Facts& facts) {
    facts.container = "WAV";
    facts.audio = true;
    const auto riff = readAt(stream, 0, 12);
    if (!startsWith(riff, "RIFF") && !startsWith(riff, "RF64")) return;
    uint64_t at = 12, dataBytes = 0;
    uint32_t byteRate = 0;
    const uint64_t total = stream.size();
    for (int chunk = 0; chunk < 64 && at + 8 <= total; ++chunk) {
        const auto header = readAt(stream, at, 8);
        if (header.size() != 8) break;
        Reader h(header);
        const auto id = std::string(h.text(4));
        uint64_t size = h.le32();
        at += 8;
        if (id == "fmt " && size >= 16) {
            const auto body = readAt(stream, at, 40);
            Reader r(body);
            auto tag = r.le16();
            facts.channels = r.le16();
            facts.sampleRate = r.le32();
            byteRate = r.le32();
            r.skip(2);
            facts.bitsPerSample = r.le16();
            if (tag == 0xFFFE && body.size() >= 26) { Reader sub(body, 24); tag = sub.le16(); }
            facts.audioCodec = audioTagName(tag);
        } else if (id == "data") {
            dataBytes = size == 0xFFFFFFFFull || at + size > total ? total - at : size;
            size = dataBytes;
        } else if (id == "LIST" && size >= 4 && size <= 64 * 1024) {
            const auto body = readAt(stream, at, static_cast<size_t>(size));
            if (startsWith(body, "INFO")) {
                Reader r(body, 4);
                while (r.left() >= 8 && !r.bad()) {
                    const auto key = std::string(r.text(4));
                    const auto length = r.le32();
                    const auto value = r.text(length);
                    r.skip(length & 1);
                    const auto text = clean(view(bytesOf(value)).substr(0, value.find('\0')));
                    if (key == "INAM") facts.tags.title = text;
                    else if (key == "IART") facts.tags.artist = text;
                    else if (key == "IPRD") facts.tags.album = text;
                    else if (key == "ICRD") facts.tags.year = text.substr(0, 4);
                    else if (key == "IGNR") facts.tags.genre = text;
                    else if (key == "ICMT") facts.tags.comment = text;
                    else if (key == "ITRK") facts.tags.track = text;
                }
            }
        }
        at += size + (size & 1);
    }
    if (byteRate && dataBytes) facts.duration = static_cast<double>(dataBytes) / byteRate;
    if (facts.sampleRate && facts.channels && facts.bitsPerSample)
        facts.bitrate = static_cast<uint64_t>(facts.sampleRate) * facts.channels * facts.bitsPerSample;
}
void aiff(const IByteStream& stream, Facts& facts) {
    facts.container = "AIFF";
    facts.audio = true;
    facts.audioCodec = "PCM";
    const auto form = readAt(stream, 0, 12);
    if (!startsWith(form, "FORM")) return;
    if (startsWith(form, "AIFC", 8)) facts.container = "AIFF-C";
    uint64_t at = 12;
    const uint64_t total = stream.size();
    for (int chunk = 0; chunk < 64 && at + 8 <= total; ++chunk) {
        const auto header = readAt(stream, at, 8);
        Reader h(header);
        const auto id = std::string(h.text(4));
        const uint64_t size = h.be32();
        at += 8;
        if (h.bad()) break;
        if (id == "COMM" && size >= 18) {
            const auto body = readAt(stream, at, 26);
            Reader r(body);
            facts.channels = r.be16();
            const auto frames = r.be32();
            facts.bitsPerSample = r.be16();
            const auto exponent = r.be16() & 0x7FFF;
            const auto mantissa = r.be64();
            const double rate = std::ldexp(static_cast<double>(mantissa), static_cast<int>(exponent) - 16383 - 63);
            if (rate > 0 && rate < 1e7) {
                facts.sampleRate = static_cast<uint32_t>(rate);
                facts.duration = static_cast<double>(frames) / rate;
                facts.bitrate = static_cast<uint64_t>(rate) * facts.channels * facts.bitsPerSample;
            }
        } else if ((id == "NAME" || id == "AUTH" || id == "ANNO") && size <= 1024) {
            const auto body = readAt(stream, at, static_cast<size_t>(size));
            const auto text = clean(view(bytesOf(view(body))).substr(0, view(body).find('\0')));
            if (id == "NAME") facts.tags.title = text;
            else if (id == "AUTH") facts.tags.artist = text;
            else facts.tags.comment = text;
        }
        at += size + (size & 1);
    }
}

// ---- the small formats with a fixed header ------------------------------------------------------------------------
namespace {
// MIDI: the length of the longest track, timed by the tempo changes of the file.
void midi(const IByteStream& stream, Facts& facts) {
    facts.container = "MIDI";
    facts.audio = true;
    facts.audioCodec = "MIDI";
    const auto data = readAt(stream, 0, Limits::head);
    Reader r(data);
    if (r.text(4) != "MThd") return;
    const auto headerLength = r.be32();
    r.skip(2);   // format
    const auto trackCount = r.be16();
    const auto division = r.be16();
    r.skip(headerLength > 6 ? headerLength - 6 : 0);
    if (r.bad() || division == 0) return;
    std::vector<std::pair<uint64_t, uint32_t>> tempos;   // (tick, microseconds per quarter note)
    uint64_t length = 0;
    for (unsigned track = 0; track < trackCount && track < 256 && r.left() >= 8; ++track) {
        if (r.text(4) != "MTrk") break;
        const uint64_t size = r.be32();
        Reader e(r.take(std::min<uint64_t>(size, r.left())));
        const auto variable = [&e] {
            uint32_t value = 0;
            for (int i = 0; i < 4; ++i) {
                const auto b = e.u8();
                value = (value << 7) | (b & 0x7Fu);
                if (!(b & 0x80)) break;
            }
            return value;
        };
        uint64_t tick = 0;
        unsigned running = 0;
        while (e.left() > 0 && !e.bad()) {
            tick += variable();
            unsigned status = e.u8();
            if (status < 0x80) {   // running status: this byte is already data
                if (!running) break;
                e.seek(e.pos() - 1);
                status = running;
            }
            if (status == 0xFF) {
                const auto type = e.u8();
                const auto body = e.take(variable());
                if (type == 0x51 && body.size() == 3)
                    tempos.emplace_back(tick, (std::to_integer<uint32_t>(body[0]) << 16) | (std::to_integer<uint32_t>(body[1]) << 8) |
                                                  std::to_integer<uint32_t>(body[2]));
                running = 0;
                if (type == 0x2F) break;
            } else if (status == 0xF0 || status == 0xF7) {
                e.skip(variable());
                running = 0;
            } else {
                running = status;
                e.skip((status & 0xF0) == 0xC0 || (status & 0xF0) == 0xD0 ? 1 : 2);
            }
        }
        length = std::max(length, tick);
    }
    if (!length) return;
    if (division & 0x8000) {   // SMPTE time: frames per second and ticks per frame
        const double perSecond = static_cast<double>(256 - (division >> 8)) * (division & 0xFF);
        if (perSecond > 0) facts.duration = static_cast<double>(length) / perSecond;
        return;
    }
    std::ranges::sort(tempos);
    double seconds = 0, micros = 500000;   // 120 beats a minute until the first change
    uint64_t at = 0;
    for (const auto& [tick, tempo] : tempos) {
        if (tick >= length) break;
        seconds += static_cast<double>(tick - at) * micros / division / 1e6;
        at = tick;
        micros = tempo;
    }
    facts.duration = seconds + static_cast<double>(length - at) * micros / division / 1e6;
}

// AMR: a 20 ms frame each, its size given by the mode in its first byte.
void amr(const IByteStream& stream, Facts& facts) {
    facts.container = "AMR";
    facts.audio = true;
    facts.audioCodec = "AMR";
    const auto data = readAt(stream, 0, Limits::head);
    const bool wide = startsWith(data, "#!AMR-WB\n");
    const size_t start = wide ? 9 : startsWith(data, "#!AMR\n") ? 6 : 0;
    if (!start) return;
    static constexpr uint8_t narrowSizes[16]{13, 14, 16, 18, 20, 21, 27, 32, 6, 0, 0, 0, 0, 0, 0, 1};
    static constexpr uint8_t wideSizes[16]{18, 24, 33, 37, 41, 47, 51, 59, 61, 6, 0, 0, 0, 0, 1, 1};
    facts.sampleRate = wide ? 16000 : 8000;
    facts.channels = 1;
    size_t at = start, frames = 0;
    while (at < data.size()) {
        const auto size = (wide ? wideSizes : narrowSizes)[(std::to_integer<unsigned>(data[at]) >> 3) & 15];
        if (!size || at + size > data.size()) break;
        at += size;
        ++frames;
    }
    if (!frames) return;
    // A file longer than what was read is timed by the part that was.
    const double covered = static_cast<double>(at - start);
    const double all = static_cast<double>(stream.size() > start ? stream.size() - start : 0);
    facts.duration = static_cast<double>(frames) * 0.02 * std::max(1.0, all / covered);
}

// Dolby Digital: the bit rate and the channel layout are in the header of the first frame.
void ac3(const IByteStream& stream, Facts& facts) {
    facts.container = "AC-3";
    facts.audio = true;
    facts.audioCodec = "Dolby Digital";
    const auto head = readAt(stream, 0, 8);
    if (head.size() < 8 || !startsWith(head, "\x0b\x77")) return;
    const auto rateCode = std::to_integer<unsigned>(head[4]) >> 6, sizeCode = std::to_integer<unsigned>(head[4]) & 0x3F;
    static constexpr unsigned rates[]{48000, 44100, 32000};
    static constexpr unsigned kilobits[]{32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640};
    if (rateCode > 2 || sizeCode > 37) return;
    facts.sampleRate = rates[rateCode];
    facts.bitrate = uint64_t{kilobits[sizeCode >> 1]} * 1000;
    facts.duration = static_cast<double>(stream.size()) * 8.0 / static_cast<double>(facts.bitrate);
    if ((std::to_integer<unsigned>(head[5]) >> 3) > 8) return;   // Dolby Digital Plus keeps its layout elsewhere
    // After the bit stream id and mode: the audio coding mode, the mix levels it implies, and the low-frequency flag.
    const unsigned bits = (std::to_integer<unsigned>(head[6]) << 8) | std::to_integer<unsigned>(head[7]);
    const unsigned mode = bits >> 13;
    unsigned used = 3;
    if ((mode & 1) && mode != 1) used += 2;
    if (mode & 4) used += 2;
    if (mode == 2) used += 2;
    static constexpr unsigned channels[]{2, 1, 2, 3, 3, 4, 4, 5};
    facts.channels = channels[mode] + ((bits >> (15 - used)) & 1);
}

// WavPack: the first block says how many samples the file has.
void wavpack(const IByteStream& stream, Facts& facts) {
    facts.container = "WavPack";
    facts.audio = true;
    facts.audioCodec = "WavPack";
    const auto first = readAt(stream, 0, 32);
    Reader r(first);
    if (r.text(4) != "wvpk") return;
    r.skip(8);   // block size, version, the high bits of the counters
    const auto total = r.le32();
    r.skip(8);   // block index, samples in the block
    const auto flags = r.le32();
    if (r.bad()) return;
    static constexpr uint32_t rates[]{6000, 8000, 9600, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000, 64000, 88200, 96000, 192000};
    if (const auto index = (flags >> 23) & 15; index < std::size(rates)) facts.sampleRate = rates[index];
    facts.bitsPerSample = ((flags & 3) + 1) * 8;
    facts.channels = (flags & 4) ? 1 : 2;
    if (facts.sampleRate && total && total != 0xFFFFFFFFu) facts.duration = static_cast<double>(total) / facts.sampleRate;
}

// True Audio: a fixed header with the format and the number of samples.
void tta(const IByteStream& stream, Facts& facts) {
    facts.container = "True Audio";
    facts.audio = true;
    facts.audioCodec = "TTA";
    const auto tag = id3Length(readAt(stream, 0, 10));
    const auto header = readAt(stream, tag, 22);
    Reader r(header);
    if (r.text(4) != "TTA1") return;
    r.skip(2);   // the format
    const auto channels = r.le16();
    const auto bits = r.le16();
    const auto rate = r.le32();
    const auto samples = r.le32();
    if (r.bad() || !rate) return;
    facts.channels = channels;
    facts.bitsPerSample = bits;
    facts.sampleRate = rate;
    if (samples) facts.duration = static_cast<double>(samples) / rate;
}

// AAC in ADTS frames: the sound is timed by counting the frames (1,024 samples each) in the first megabytes.
void adts(const IByteStream& stream, Facts& facts) {
    facts.container = "AAC";
    facts.audio = true;
    facts.audioCodec = "AAC";
    const auto tag = id3Length(readAt(stream, 0, 10));
    const auto data = readAt(stream, tag, Limits::head);
    static constexpr unsigned rates[]{96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
    size_t at = 0, frames = 0;
    while (at + 7 <= data.size()) {
        if (std::to_integer<unsigned>(data[at]) != 0xFF || (std::to_integer<unsigned>(data[at + 1]) & 0xF6) != 0xF0) break;
        const auto rateIndex = (std::to_integer<unsigned>(data[at + 2]) >> 2) & 15;
        const size_t size = ((std::to_integer<size_t>(data[at + 3]) & 3) << 11) | (std::to_integer<size_t>(data[at + 4]) << 3) |
                            (std::to_integer<size_t>(data[at + 5]) >> 5);
        if (rateIndex >= std::size(rates) || size < 7 || at + size > data.size()) break;
        if (!frames) {
            facts.sampleRate = rates[rateIndex];
            facts.channels = ((std::to_integer<unsigned>(data[at + 2]) & 1) << 2) | (std::to_integer<unsigned>(data[at + 3]) >> 6);
            if (facts.channels == 7) facts.channels = 8;
        }
        at += size;
        ++frames;
    }
    if (!frames || !facts.sampleRate) return;
    const double covered = static_cast<double>(at);
    const double all = static_cast<double>(stream.size() > tag ? stream.size() - tag : 0);
    facts.duration = static_cast<double>(frames) * 1024.0 / facts.sampleRate * std::max(1.0, all / covered);
}
}

// ---- detection ----------------------------------------------------------------------------------------------------
namespace {
enum class Kind { unknown, mp3, flac, ogg, wav, aiff, mp4, matroska, asf, avi, flv, midi, amr, ac3, dts, ape, wavpack, tta,
                  dsf, caf, mpc, au, real, mpeg, adts };

bool isAdts(Bytes b, size_t at) noexcept {
    return at + 7 <= b.size() && std::to_integer<unsigned>(b[at]) == 0xFF && (std::to_integer<unsigned>(b[at + 1]) & 0xF6) == 0xF0;
}
Kind detect(Bytes b, std::string_view ext) noexcept {
    if (b.size() < 8) return Kind::unknown;
    size_t at = 0;
    if (const auto tag = id3Length(b)) {
        at = tag;
        if (at + 8 > b.size()) {   // the tag is longer than the bytes looked at: the extension says what follows it
            if (ext == ".flac") return Kind::flac;
            if (ext == ".aac") return Kind::adts;
            if (ext == ".ape") return Kind::ape;
            if (ext == ".wv") return Kind::wavpack;
            return Kind::mp3;
        }
    }
    if (startsWith(b, "fLaC", at)) return Kind::flac;
    if (startsWith(b, "MAC ", at)) return Kind::ape;
    if (startsWith(b, "wvpk", at)) return Kind::wavpack;
    if (startsWith(b, "MPCK", at) || startsWith(b, "MP+", at)) return Kind::mpc;
    if (startsWith(b, "TTA1", at)) return Kind::tta;
    if (frameAt(b, at)) return Kind::mp3;
    if (isAdts(b, at)) return Kind::adts;
    if (at) return Kind::unknown;
    if (startsWith(b, "OggS")) return Kind::ogg;
    if (startsWith(b, "RIFF") || startsWith(b, "RF64")) {
        if (startsWith(b, "WAVE", 8)) return Kind::wav;
        if (startsWith(b, "AVI ", 8)) return Kind::avi;
        return Kind::unknown;
    }
    if (startsWith(b, "FORM") && (startsWith(b, "AIFF", 8) || startsWith(b, "AIFC", 8))) return Kind::aiff;
    if (startsWith(b, "ftyp", 4) || startsWith(b, "moov", 4) || startsWith(b, "mdat", 4) || startsWith(b, "free", 4) ||
        startsWith(b, "wide", 4) || startsWith(b, "skip", 4) || startsWith(b, "pnot", 4))
        return Kind::mp4;
    if (startsWith(b, "\x1a\x45\xdf\xa3")) return Kind::matroska;
    if (startsWith(b, "\x30\x26\xb2\x75\x8e\x66\xcf\x11")) return Kind::asf;
    if (startsWith(b, "FLV") && std::to_integer<unsigned>(b[3]) == 1) return Kind::flv;
    if (startsWith(b, "MThd")) return Kind::midi;
    if (startsWith(b, "#!AMR")) return Kind::amr;
    if (startsWith(b, "\x0b\x77")) return Kind::ac3;
    if (startsWith(b, "\x7f\xfe\x80\x01") || startsWith(b, "\xfe\x7f\x01\x80")) return Kind::dts;
    if (startsWith(b, "DSD ")) return Kind::dsf;
    if (startsWith(b, "caff")) return Kind::caf;
    if (startsWith(b, ".snd") || startsWith(b, "\x2e\x52\x4d\x46")) return startsWith(b, ".snd") ? Kind::au : Kind::real;
    if (startsWith(b, std::string_view("\x00\x00\x01\xba", 4)) || startsWith(b, std::string_view("\x00\x00\x01\xb3", 4))) return Kind::mpeg;
    if (std::to_integer<unsigned>(b[0]) == 0x47 && b.size() >= 377 && std::to_integer<unsigned>(b[188]) == 0x47 &&
        std::to_integer<unsigned>(b[376]) == 0x47)
        return Kind::mpeg;
    if (b.size() >= 196 && std::to_integer<unsigned>(b[4]) == 0x47 && std::to_integer<unsigned>(b[196]) == 0x47) return Kind::mpeg;   // 192-byte M2TS packets
    return Kind::unknown;
}
}

bool recognised(Bytes prefix, std::string_view extension) noexcept {
    return detect(prefix, extension) != Kind::unknown;
}

Result<Facts> readFacts(const IByteStream& stream, std::string_view extension) try {
    const auto head = readAt(stream, 0, 64 * 1024);
    Facts facts;
    switch (detect(head, extension)) {
    case Kind::mp3: mp3(stream, facts); break;
    case Kind::flac: flac(stream, facts); break;
    case Kind::ogg: ogg(stream, facts); break;
    case Kind::wav: wav(stream, facts); break;
    case Kind::aiff: aiff(stream, facts); break;
    case Kind::mp4: mp4(stream, facts); break;
    case Kind::matroska: matroska(stream, facts); break;
    case Kind::asf: asf(stream, facts); break;
    case Kind::avi: avi(stream, facts); break;
    case Kind::flv: flv(stream, facts); break;
    case Kind::midi: midi(stream, facts); break;
    case Kind::amr: amr(stream, facts); break;
    case Kind::ac3: ac3(stream, facts); break;
    case Kind::dts: facts.container = "DTS"; facts.audio = true; facts.audioCodec = "DTS"; break;
    case Kind::ape: facts.container = "Monkey's Audio"; facts.audio = true; facts.audioCodec = "Monkey's Audio"; break;
    case Kind::wavpack: wavpack(stream, facts); break;
    case Kind::tta: tta(stream, facts); break;
    case Kind::dsf: facts.container = "DSD"; facts.audio = true; facts.audioCodec = "DSD"; break;
    case Kind::caf: facts.container = "Core Audio Format"; facts.audio = true; break;
    case Kind::mpc: facts.container = "Musepack"; facts.audio = true; facts.audioCodec = "Musepack"; break;
    case Kind::au: facts.container = "AU"; facts.audio = true; facts.audioCodec = "PCM"; break;
    case Kind::adts: adts(stream, facts); break;
    case Kind::real: facts.container = "RealMedia"; facts.video = std::ranges::contains(std::array<std::string_view, 2>{".rm", ".rmvb"}, extension); facts.audio = !facts.video; break;
    case Kind::mpeg: facts.container = "MPEG"; facts.video = !std::ranges::contains(std::array<std::string_view, 1>{".mp2"}, extension); facts.audio = !facts.video; break;
    case Kind::unknown: return fail("Content does not match extension", WINCODEC_ERR_UNKNOWNIMAGEFORMAT);
    }
    if (facts.bitrate == 0 && facts.duration > 0)
        facts.bitrate = static_cast<uint64_t>(static_cast<double>(stream.size()) * 8.0 / facts.duration);
    return facts;
} catch (const std::bad_alloc&) {
    return fail("Out of memory while reading the file", E_OUTOFMEMORY);
} catch (const std::exception&) {
    return fail("Invalid or unsupported media file", E_FAIL);
}

bool neverPlayable(const Facts& facts, std::string_view) noexcept {
    // Formats with no Media Foundation decoder or demuxer on any Windows edition. Theora is not here: the "Web Media
    // Extensions" that Windows 11 usually has add it, so a video file is asked instead (see askWindows).
    static constexpr std::string_view containers[]{"Monkey's Audio", "WavPack", "True Audio", "DSD", "Musepack", "RealMedia",
                                                   "MIDI", "Core Audio Format", "FLV", "AIFF", "AIFF-C", "AU"};
    static constexpr std::string_view codecs[]{"Speex", "Sorenson H.263", "VP6", "Real Video"};
    return std::ranges::contains(containers, std::string_view(facts.container)) ||
           std::ranges::contains(codecs, std::string_view(facts.videoCodec)) ||
           std::ranges::contains(codecs, std::string_view(facts.audioCodec));
}
}
