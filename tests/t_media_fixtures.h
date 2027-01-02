#pragma once
#include "harness.h"
#include <cmath>
#include <numbers>

// windows.h defines `near` and `far` as empty macros (a Win16 leftover); the tests use `near` as a function name.
#undef near
#undef far

// Audio and video files built in memory: the headers and tags the container parsers read, plus real PCM samples for WAV
// (the one format Media Foundation plays without any codec).
namespace tests::fixture {

inline void addText(Buffer& out, std::string_view s) {
    const auto b = bytes(s);
    out.insert(out.end(), b.begin(), b.end());
}
inline void addBytes(Buffer& out, const Buffer& b) { out.insert(out.end(), b.begin(), b.end()); }
inline void addLE(Buffer& out, uint64_t v, size_t n) {
    for (size_t i = 0; i < n; ++i) out.push_back(static_cast<std::byte>((v >> (8 * i)) & 255));
}
inline void addBE(Buffer& out, uint64_t v, size_t n) {
    for (size_t i = n; i-- > 0;) out.push_back(static_cast<std::byte>((v >> (8 * i)) & 255));
}
inline void addZeros(Buffer& out, size_t n) { out.resize(out.size() + n, std::byte{0}); }
template<class... Parts> Buffer cat(const Parts&... parts) {
    Buffer out;
    (addBytes(out, parts), ...);
    return out;
}

// ---- RIFF: WAV and AVI ----------------------------------------------------------------------------------------------
inline Buffer riffChunk(std::string_view id, const Buffer& body) {
    Buffer b;
    addText(b, id);
    addLE(b, body.size(), 4);
    addBytes(b, body);
    if (body.size() & 1) b.push_back(std::byte{0});
    return b;
}
inline Buffer riffList(std::string_view form, const Buffer& body) {
    Buffer inner;
    addText(inner, form);
    addBytes(inner, body);
    return riffChunk("LIST", inner);
}
inline Buffer riffFile(std::string_view form, const Buffer& body) {
    Buffer out;
    addText(out, "RIFF");
    addLE(out, 4 + body.size(), 4);
    addText(out, form);
    addBytes(out, body);
    return out;
}

struct Tone {
    uint32_t rate = 22050;
    uint16_t channels = 1;
    double seconds = 1.0;
    double amplitude = 0.27;   // of full scale
};
using Info = std::vector<std::pair<std::string, std::string>>;

// 16-bit PCM: a 440 Hz sine, optionally with a LIST/INFO chunk of tags.
inline Buffer wavFile(Tone tone = {}, const Info& info = {}) {
    const auto frames = static_cast<uint32_t>(tone.rate * tone.seconds);
    const uint32_t dataBytes = frames * tone.channels * 2;
    Buffer fmt;
    addLE(fmt, 1, 2);
    addLE(fmt, tone.channels, 2);
    addLE(fmt, tone.rate, 4);
    addLE(fmt, tone.rate * tone.channels * 2, 4);
    addLE(fmt, tone.channels * 2, 2);
    addLE(fmt, 16, 2);
    Buffer body = riffChunk("fmt ", fmt);
    if (!info.empty()) {
        Buffer entries;
        for (const auto& [key, value] : info) {
            Buffer v;
            addText(v, value);
            v.push_back(std::byte{0});
            addBytes(entries, riffChunk(key, v));
        }
        addBytes(body, riffList("INFO", entries));
    }
    Buffer samples;
    samples.reserve(dataBytes);
    for (uint32_t i = 0; i < frames; ++i) {
        const auto sample = static_cast<int16_t>(std::lround(std::sin(2 * std::numbers::pi * 440 * i / tone.rate) * 32767 * tone.amplitude));
        for (uint16_t c = 0; c < tone.channels; ++c) addLE(samples, static_cast<uint16_t>(sample), 2);
    }
    addBytes(body, riffChunk("data", samples));
    return riffFile("WAVE", body);
}

// An AVI with one video stream (and optionally one audio stream); the frames themselves are absent.
inline Buffer aviFile(uint32_t width, uint32_t height, uint32_t frames, uint32_t microsPerFrame, std::string_view codec,
                      bool audio = false, const Info& info = {}) {
    Buffer avih;
    addLE(avih, microsPerFrame, 4);
    addZeros(avih, 12);
    addLE(avih, frames, 4);
    addZeros(avih, 12);
    addLE(avih, width, 4);
    addLE(avih, height, 4);
    addZeros(avih, 16);
    Buffer strh;
    addText(strh, "vids");
    addText(strh, codec);
    addZeros(strh, 48);
    Buffer strf;
    addLE(strf, 40, 4);
    addLE(strf, width, 4);
    addLE(strf, height, 4);
    addLE(strf, 1, 2);
    addLE(strf, 24, 2);
    addText(strf, codec);
    addZeros(strf, 20);
    Buffer streams = riffChunk("avih", avih);
    addBytes(streams, riffList("strl", cat(riffChunk("strh", strh), riffChunk("strf", strf))));
    if (audio) {
        Buffer audioHeader;
        addText(audioHeader, "auds");
        addZeros(audioHeader, 52);
        Buffer format;
        addLE(format, 0x55, 2);   // MP3
        addLE(format, 2, 2);
        addLE(format, 44100, 4);
        addLE(format, 16000, 4);
        addLE(format, 1, 2);
        addLE(format, 0, 2);
        addZeros(format, 2);
        addBytes(streams, riffList("strl", cat(riffChunk("strh", audioHeader), riffChunk("strf", format))));
    }
    Buffer body = riffList("hdrl", streams);
    if (!info.empty()) {
        Buffer entries;
        for (const auto& [key, value] : info) {
            Buffer v;
            addText(v, value);
            v.push_back(std::byte{0});
            addBytes(entries, riffChunk(key, v));
        }
        addBytes(body, riffList("INFO", entries));
    }
    addBytes(body, riffList("movi", {}));
    return riffFile("AVI ", body);
}

// ---- MP3 ------------------------------------------------------------------------------------------------------------
inline Buffer id3Frame(std::string_view id, const Buffer& body) {
    Buffer f;
    addText(f, id);
    addBE(f, body.size(), 4);
    addBE(f, 0, 2);
    addBytes(f, body);
    return f;
}
inline Buffer id3Text(std::string_view id, std::string_view value) {   // ISO-8859-1
    Buffer body{std::byte{0}};
    addText(body, value);
    return id3Frame(id, body);
}
inline Buffer id3Picture(const Buffer& image, std::string_view mime = "image/png") {
    Buffer body{std::byte{0}};   // encoding
    addText(body, mime);
    body.push_back(std::byte{0});
    body.push_back(std::byte{3});   // the front cover
    body.push_back(std::byte{0});   // an empty description
    addBytes(body, image);
    return id3Frame("APIC", body);
}
// An ID3v2.3 tag made of `frames`.
inline Buffer id3Tag(const std::vector<Buffer>& frames) {
    Buffer body;
    for (const auto& f : frames) addBytes(body, f);
    Buffer tag;
    addText(tag, "ID3");
    tag.push_back(std::byte{3});
    tag.push_back(std::byte{0});
    tag.push_back(std::byte{0});
    for (int shift = 21; shift >= 0; shift -= 7) tag.push_back(static_cast<std::byte>((body.size() >> shift) & 0x7F));
    addBytes(tag, body);
    return tag;
}
// MPEG-1 Layer III, 128 kbit/s, 44.1 kHz, stereo: 417-byte frames of 1152 samples each.
inline Buffer mp3Frames(int count) {
    Buffer out;
    for (int i = 0; i < count; ++i) {
        for (const int b : {0xFF, 0xFB, 0x90, 0x00}) out.push_back(static_cast<std::byte>(b));
        addZeros(out, 413);
    }
    return out;
}

// ---- FLAC and Ogg ---------------------------------------------------------------------------------------------------
inline Buffer vorbisComments(const Info& entries) {
    Buffer out;
    addLE(out, 3, 4);
    addText(out, "eve");
    addLE(out, entries.size(), 4);
    for (const auto& [key, value] : entries) {
        addLE(out, key.size() + 1 + value.size(), 4);
        addText(out, key + "=" + value);
    }
    return out;
}
inline Buffer flacBlock(unsigned type, bool last, const Buffer& body) {
    Buffer b{static_cast<std::byte>((last ? 0x80 : 0) | type)};
    addBE(b, body.size(), 3);
    addBytes(b, body);
    return b;
}
inline Buffer flacFile(uint32_t rate, uint32_t channels, uint32_t bits, uint64_t samples, const Info& tags = {},
                       const Buffer& picture = {}) {
    Buffer info;
    addBE(info, 4096, 2);
    addBE(info, 4096, 2);
    addBE(info, 0, 3);
    addBE(info, 0, 3);
    addBE(info, (uint64_t{rate} << 44) | (uint64_t{channels - 1} << 41) | (uint64_t{bits - 1} << 36) | samples, 8);
    addZeros(info, 16);
    Buffer out;
    addText(out, "fLaC");
    const bool comments = !tags.empty();
    addBytes(out, flacBlock(0, !comments && picture.empty(), info));
    if (comments) addBytes(out, flacBlock(4, picture.empty(), vorbisComments(tags)));
    if (!picture.empty()) {
        Buffer body;
        addBE(body, 3, 4);
        addBE(body, 9, 4);
        addText(body, "image/png");
        addBE(body, 0, 4);
        addBE(body, 0, 4);
        addBE(body, 0, 4);
        addBE(body, 0, 4);
        addBE(body, 0, 4);
        addBE(body, picture.size(), 4);
        addBytes(body, picture);
        addBytes(out, flacBlock(6, true, body));
    }
    addText(out, std::string(64, '\x55'));   // a little "audio"
    return out;
}

inline Buffer oggPage(unsigned type, uint64_t granule, unsigned sequence, const Buffer& packet, uint32_t serial = 0x5eed) {
    Buffer p;
    addText(p, "OggS");
    p.push_back(std::byte{0});
    p.push_back(static_cast<std::byte>(type));
    addLE(p, granule, 8);
    addLE(p, serial, 4);
    addLE(p, sequence, 4);
    addLE(p, 0, 4);
    std::vector<unsigned> lacing;
    for (auto left = packet.size(); ; left -= 255) {
        if (left < 255) { lacing.push_back(static_cast<unsigned>(left)); break; }
        lacing.push_back(255);
    }
    p.push_back(static_cast<std::byte>(lacing.size()));
    for (const auto lace : lacing) p.push_back(static_cast<std::byte>(lace));
    addBytes(p, packet);
    return p;
}
// Ogg Opus: the identification page, the comment page and a last page whose granule position gives the length.
inline Buffer opusFile(double seconds, uint32_t channels, const Info& tags) {
    Buffer head;
    addText(head, "OpusHead");
    head.push_back(std::byte{1});
    head.push_back(static_cast<std::byte>(channels));
    addLE(head, 312, 2);
    addLE(head, 48000, 4);
    addLE(head, 0, 2);
    head.push_back(std::byte{0});
    Buffer comments;
    addText(comments, "OpusTags");
    addBytes(comments, vorbisComments(tags));
    const auto granule = static_cast<uint64_t>(seconds * 48000) + 312;
    return cat(oggPage(2, 0, 0, head), oggPage(0, 0, 1, comments), oggPage(4, granule, 2, Buffer(40, std::byte{0x11})));
}
// Ogg Theora video with Vorbis sound: both identification pages come first, then the comment pages, then the last page of
// each stream. The video's granule position counts the frames up to the last key frame above its low 6 bits and the
// frames since that key frame in them.
inline Buffer theoraVideoFile(uint32_t width, uint32_t height, uint32_t fps, uint64_t frames, uint32_t soundRate,
                              uint64_t samples, const Info& tags) {
    constexpr uint32_t videoSerial = 1, soundSerial = 2;
    Buffer video{std::byte{0x80}};
    addText(video, "theora");
    addBE(video, 0x030201, 3);             // version 3.2.1
    addBE(video, (width + 15) / 16, 2);    // size in macroblocks
    addBE(video, (height + 15) / 16, 2);
    addBE(video, width, 3);
    addBE(video, height, 3);
    addBE(video, 0, 2);                    // picture offset
    addBE(video, fps, 4);
    addBE(video, 1, 4);
    addBE(video, 1, 3);                    // pixel aspect ratio
    addBE(video, 1, 3);
    addBE(video, 0, 1);                    // colour space
    addBE(video, 0, 3);                    // nominal bit rate
    addBE(video, 6 << 5, 2);               // quality 0, key frame shift 6, pixel format 0
    Buffer sound{std::byte{1}};
    addText(sound, "vorbis");
    addLE(sound, 0, 4);                    // version
    sound.push_back(std::byte{2});         // channels
    addLE(sound, soundRate, 4);
    addLE(sound, 0, 4);
    addLE(sound, 96000, 4);                // nominal bit rate
    addLE(sound, 0, 4);
    sound.push_back(std::byte{0xb8});      // block sizes
    sound.push_back(std::byte{1});         // framing
    Buffer videoComments{std::byte{0x81}};
    addText(videoComments, "theora");
    addBytes(videoComments, vorbisComments(tags));
    Buffer soundComments{std::byte{3}};
    addText(soundComments, "vorbis");
    addBytes(soundComments, vorbisComments({}));
    const uint64_t granule = ((frames / 64 * 64) << 6) + frames % 64;
    return cat(oggPage(2, 0, 0, video, videoSerial), oggPage(2, 0, 0, sound, soundSerial),
               oggPage(0, 0, 1, videoComments, videoSerial), oggPage(0, 0, 1, soundComments, soundSerial),
               oggPage(4, granule, 2, Buffer(40, std::byte{0x11}), videoSerial),
               oggPage(4, samples, 2, Buffer(40, std::byte{0x22}), soundSerial));
}

// ---- small formats with a fixed header -----------------------------------------------------------------------------
inline Buffer variableLength(uint32_t value) {
    Buffer out;
    for (int shift = 21; shift > 0; shift -= 7)
        if (value >> shift) out.push_back(static_cast<std::byte>(((value >> shift) & 0x7F) | 0x80));
    out.push_back(static_cast<std::byte>(value & 0x7F));
    return out;
}
// A standard MIDI file with one track: each event comes with the number of ticks since the one before it.
inline Buffer midiFile(uint16_t division, const std::vector<std::pair<uint32_t, Buffer>>& events) {
    Buffer track;
    for (const auto& [delta, event] : events) {
        addBytes(track, variableLength(delta));
        addBytes(track, event);
    }
    Buffer out;
    addText(out, "MThd");
    addBE(out, 6, 4);
    addBE(out, 0, 2);
    addBE(out, 1, 2);
    addBE(out, division, 2);
    addText(out, "MTrk");
    addBE(out, track.size(), 4);
    addBytes(out, track);
    return out;
}
inline Buffer midiTempo(uint32_t microsPerQuarter) {
    Buffer event{std::byte{0xFF}, std::byte{0x51}, std::byte{3}};
    addBE(event, microsPerQuarter, 3);
    return event;
}
inline Buffer midiEnd() { return {std::byte{0xFF}, std::byte{0x2F}, std::byte{0}}; }

// Adaptive Multi-Rate: one 20 ms frame of 12.2 kbit/s speech is 32 bytes (or 61 bytes at 23.85 kbit/s in the wide band).
inline Buffer amrFile(int frames, bool wide = false) {
    Buffer out;
    addText(out, wide ? "#!AMR-WB\n" : "#!AMR\n");
    for (int i = 0; i < frames; ++i) {
        out.push_back(static_cast<std::byte>(wide ? (8 << 3) | 4 : (7 << 3) | 4));
        addZeros(out, wide ? 60 : 31);
    }
    return out;
}
// AAC-LC, 44.1 kHz, stereo, in ADTS frames of 100 bytes.
inline Buffer adtsFrames(int count) {
    Buffer out;
    for (int i = 0; i < count; ++i) {
        for (const int b : {0xFF, 0xF1, 0x50, 0x80, 100 >> 3, ((100 & 7) << 5) | 0x1F, 0xFC}) out.push_back(static_cast<std::byte>(b));
        addZeros(out, 93);
    }
    return out;
}
// Dolby Digital: 44.1 kHz at 128 kbit/s, stereo with a low-frequency channel.
inline Buffer ac3File(size_t bytes) {
    Buffer out;
    for (const int b : {0x0B, 0x77, 0x00, 0x00, (1 << 6) | 16, 8 << 3, 0x44, 0x00}) out.push_back(static_cast<std::byte>(b));
    addZeros(out, bytes - out.size());
    return out;
}
inline Buffer wavpackFile(uint32_t rate, bool mono, uint32_t samples) {
    static constexpr uint32_t rates[]{6000, 8000, 9600, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000, 64000, 88200, 96000, 192000};
    const auto index = static_cast<uint32_t>(std::ranges::find(rates, rate) - std::begin(rates));
    Buffer out;
    addText(out, "wvpk");
    addLE(out, 24, 4);                     // block size
    addLE(out, 0x410, 2);                  // version
    addLE(out, 0, 2);
    addLE(out, samples, 4);
    addLE(out, 0, 4);                      // block index
    addLE(out, samples, 4);                // samples in the block
    addLE(out, 1 | (mono ? 4u : 0u) | (index << 23), 4);   // 16 bits, channels, rate
    addLE(out, 0, 4);                      // checksum
    addZeros(out, 64);
    return out;
}
inline Buffer ttaFile(uint32_t rate, uint16_t channels, uint16_t bits, uint32_t samples) {
    Buffer out;
    addText(out, "TTA1");
    addLE(out, 1, 2);
    addLE(out, channels, 2);
    addLE(out, bits, 2);
    addLE(out, rate, 4);
    addLE(out, samples, 4);
    addLE(out, 0, 4);
    addZeros(out, 64);
    return out;
}

// ---- MP4 and QuickTime ----------------------------------------------------------------------------------------------
inline Buffer box(std::string_view type, const Buffer& body = {}) {
    Buffer b;
    addBE(b, 8 + body.size(), 4);
    addText(b, type);
    addBytes(b, body);
    return b;
}
struct Mp4Track {
    bool video = true;
    std::string format = "avc1";   // the sample entry's four characters
    uint32_t width = 640, height = 360;
    uint32_t channels = 2, sampleRate = 48000;
    uint32_t timescale = 1000;
    uint32_t duration = 10000;     // in `timescale` units
    uint32_t samples = 0;
};
inline Buffer mp4Track(const Mp4Track& t) {
    Buffer tkhd;
    addBE(tkhd, 0, 4);
    addZeros(tkhd, 72);   // through the matrix
    addBE(tkhd, uint64_t{t.video ? t.width : 0} << 16, 4);
    addBE(tkhd, uint64_t{t.video ? t.height : 0} << 16, 4);
    Buffer mdhd;
    addBE(mdhd, 0, 4);
    addZeros(mdhd, 8);
    addBE(mdhd, t.timescale, 4);
    addBE(mdhd, t.duration, 4);
    addZeros(mdhd, 4);
    Buffer hdlr;
    addBE(hdlr, 0, 4);
    addBE(hdlr, 0, 4);
    addText(hdlr, t.video ? "vide" : "soun");
    addZeros(hdlr, 12);
    addText(hdlr, std::string_view("eve\0", 4));
    Buffer entry;
    addZeros(entry, 6);
    addBE(entry, 1, 2);
    if (t.video) {
        addZeros(entry, 16);
        addBE(entry, t.width, 2);
        addBE(entry, t.height, 2);
        addZeros(entry, 50);
    } else {
        addZeros(entry, 8);
        addBE(entry, t.channels, 2);
        addBE(entry, 16, 2);
        addZeros(entry, 4);
        addBE(entry, t.sampleRate, 2);
        addZeros(entry, 2);
    }
    Buffer stsd;
    addBE(stsd, 0, 4);
    addBE(stsd, 1, 4);
    addBE(stsd, 8 + entry.size(), 4);
    addText(stsd, t.format);
    addBytes(stsd, entry);
    Buffer stts;
    addBE(stts, 0, 4);
    addBE(stts, 1, 4);
    addBE(stts, t.samples, 4);
    addBE(stts, t.samples ? t.duration / t.samples : 0, 4);
    const auto stbl = box("stbl", cat(box("stsd", stsd), box("stts", stts)));
    return box("trak", cat(box("tkhd", tkhd), box("mdia", cat(box("mdhd", mdhd), box("hdlr", hdlr), box("minf", stbl)))));
}
inline Buffer mp4Text(std::string_view name, std::string_view value) {
    Buffer data;
    addBE(data, 1, 4);
    addBE(data, 0, 4);
    addText(data, value);
    return box(name, box("data", data));
}
inline Buffer mp4Cover(const Buffer& png) {
    Buffer data;
    addBE(data, 14, 4);
    addBE(data, 0, 4);
    addBytes(data, png);
    return box("covr", box("data", data));
}
inline Buffer mp4File(std::string_view brand, double seconds, const std::vector<Mp4Track>& tracks, const Buffer& tags = {}) {
    Buffer ftyp;
    addText(ftyp, brand);
    addBE(ftyp, 0, 4);
    addText(ftyp, "isom");
    Buffer mvhd;
    addBE(mvhd, 0, 4);
    addZeros(mvhd, 8);
    addBE(mvhd, 1000, 4);
    addBE(mvhd, static_cast<uint64_t>(seconds * 1000), 4);
    addZeros(mvhd, 80);
    Buffer moov = box("mvhd", mvhd);
    for (const auto& t : tracks) addBytes(moov, mp4Track(t));
    if (!tags.empty()) {
        Buffer meta;
        addBE(meta, 0, 4);
        addBytes(meta, box("ilst", tags));
        addBytes(moov, box("udta", box("meta", meta)));
    }
    return cat(box("ftyp", ftyp), box("mdat", Buffer(32, std::byte{0})), box("moov", moov));
}

// ---- Matroska and WebM ----------------------------------------------------------------------------------------------
inline Buffer ebml(uint32_t id, const Buffer& body) {
    Buffer e;
    const int idBytes = id > 0xFFFFFF ? 4 : id > 0xFFFF ? 3 : id > 0xFF ? 2 : 1;
    addBE(e, id, static_cast<size_t>(idBytes));
    int length = 1;
    while (body.size() >= (uint64_t{1} << (7 * length)) - 1) ++length;
    addBE(e, (uint64_t{1} << (7 * length)) | body.size(), static_cast<size_t>(length));
    addBytes(e, body);
    return e;
}
inline Buffer ebmlNumber(uint32_t id, uint64_t value) {
    Buffer n;
    int bytesNeeded = 1;
    while (bytesNeeded < 8 && value >> (8 * bytesNeeded)) ++bytesNeeded;
    addBE(n, value, static_cast<size_t>(bytesNeeded));
    return ebml(id, n);
}
inline Buffer ebmlString(uint32_t id, std::string_view s) {
    Buffer b;
    addText(b, s);
    return ebml(id, b);
}
inline Buffer ebmlDouble(uint32_t id, double value) {
    Buffer b;
    uint64_t bits;
    std::memcpy(&bits, &value, 8);
    addBE(b, bits, 8);
    return ebml(id, b);
}
struct MatroskaTrack {
    bool video = true;
    std::string codec = "V_VP9";
    uint32_t width = 1280, height = 720, channels = 2;
    double rate = 48000;
};
inline Buffer matroskaFile(std::string_view docType, double seconds, const std::vector<MatroskaTrack>& tracks,
                           std::string_view title = {}) {
    Buffer info = ebmlNumber(0x2AD7B1, 1'000'000);
    addBytes(info, ebmlDouble(0x4489, seconds * 1000));
    if (!title.empty()) addBytes(info, ebmlString(0x7BA9, title));
    Buffer list;
    for (const auto& t : tracks) {
        Buffer entry = ebmlNumber(0x83, t.video ? 1 : 2);
        addBytes(entry, ebmlString(0x86, t.codec));
        if (t.video) addBytes(entry, ebml(0xE0, cat(ebmlNumber(0xB0, t.width), ebmlNumber(0xBA, t.height))));
        else addBytes(entry, ebml(0xE1, cat(ebmlDouble(0xB5, t.rate), ebmlNumber(0x9F, t.channels))));
        addBytes(list, ebml(0xAE, entry));
    }
    const auto segment = ebml(0x18538067, cat(ebml(0x1549A966, info), ebml(0x1654AE6B, list)));
    return cat(ebml(0x1A45DFA3, ebmlString(0x4282, docType)), segment);
}

}
