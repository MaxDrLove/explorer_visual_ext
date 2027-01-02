#include "media_reader.h"
#include <bit>
#include <cmath>

// Audio and video container parsers, part 2: MP4/QuickTime, Matroska/WebM, ASF (WMV/WMA), AVI and FLV.
namespace eve::media {
namespace {
constexpr size_t maxMoov = 48 * MiB;

// ---- MP4 and QuickTime --------------------------------------------------------------------------------------------
struct Track {
    bool video{}, audio{};
    std::string codec;
    UINT width{}, height{};
    uint32_t sampleRate{}, channels{}, bits{};
    uint32_t timescale{};
    uint64_t duration{}, samples{};
};

// Calls visit(type, body) for each box in `b`.
template<class Visit>
void boxes(Bytes b, Visit&& visit) {
    Reader r(b);
    while (r.left() >= 8 && !r.bad()) {
        uint64_t size = r.be32();
        const auto type = r.be32();
        size_t header = 8;
        if (size == 1) { size = r.be64(); header = 16; }
        else if (size == 0) size = r.left() + header;
        if (size < header || size - header > r.left()) break;
        visit(type, r.take(size - header));
    }
}

std::string mp4Codec(uint32_t format, Bytes entry) {
    const auto f = fourccText(format);
    if (f == "avc1" || f == "avc3") return "H.264";
    if (f == "hvc1" || f == "hev1") return "H.265 (HEVC)";
    if (f == "av01") return "AV1";
    if (f == "vp09") return "VP9";
    if (f == "vp08") return "VP8";
    if (f == "mp4v") return "MPEG-4 Visual";
    if (f == "jpeg" || f == "mjpa" || f == "mjpb") return "Motion JPEG";
    if (f == "apch" || f == "apcn" || f == "apcs" || f == "apco" || f == "ap4h" || f == "ap4x") return "Apple ProRes";
    if (f == "s263" || f == "h263") return "H.263";
    if (f == "dvc " || f == "dvcp" || f == "dvpp") return "DV";
    if (f == "alac") return "ALAC";
    if (f == "ac-3") return "Dolby Digital";
    if (f == "ec-3") return "Dolby Digital Plus";
    if (f == "Opus") return "Opus";
    if (f == "fLaC") return "FLAC";
    if (f == "samr" || f == "sawb") return "AMR";
    if (f == "sowt" || f == "twos" || f == "lpcm" || f == "in24" || f == "in32" || f == "fl32" || f == "fl64" || f == "raw ") return "PCM";
    if (f == "ulaw" || f == ".mp3") return f == ".mp3" ? "MP3" : "\xCE\xBC-law";
    if (f == "mp4a") {
        // The object type of the elementary stream descriptor tells AAC from MP3.
        const auto at = view(entry).find("esds");
        if (at != std::string_view::npos && at + 8 <= entry.size()) {
            Reader r(entry, at + 8);
            for (int i = 0; i < 6 && !r.bad(); ++i) {
                const auto tag = r.u8();
                uint32_t length = 0;
                for (int k = 0; k < 4; ++k) {
                    const auto c = r.u8();
                    length = (length << 7) | (c & 0x7F);
                    if (!(c & 0x80)) break;
                }
                if (tag == 3) r.skip(3);
                else if (tag == 4) {
                    const auto type = r.u8();
                    if (type == 0x69 || type == 0x6B) return "MP3";
                    if (type == 0xA5) return "Dolby Digital";
                    if (type == 0xA6) return "Dolby Digital Plus";
                    return "AAC";
                } else r.skip(length);
            }
        }
        return "AAC";
    }
    return f;
}

void sampleDescription(Bytes stsd, Track& t) {
    Reader r(stsd);
    r.skip(4);
    if (r.be32() == 0) return;
    const uint64_t size = r.be32();
    const auto format = r.be32();
    if (r.bad() || size < 16) return;
    const auto entry = r.take(std::min<uint64_t>(size - 8, r.left()));
    t.codec = mp4Codec(format, entry);
    Reader e(entry, 8);
    if (t.video) {
        e.skip(16);
        t.width = e.be16();
        t.height = e.be16();
    } else if (t.audio) {
        e.skip(8);
        t.channels = e.be16();
        t.bits = e.be16();
        e.skip(4);
        t.sampleRate = e.be16();
    }
}

void timeToSample(Bytes stts, Track& t) {
    Reader r(stts);
    r.skip(4);
    const auto count = r.be32();
    for (uint32_t i = 0; i < count && i < 65536 && !r.bad(); ++i) {
        t.samples += r.be32();
        r.be32();
    }
}

void track(Bytes trak, std::vector<Track>& tracks) {
    Track t;
    boxes(trak, [&](uint32_t type, Bytes body) {
        const auto name = fourccText(type);
        if (name == "tkhd" && body.size() >= 84) {
            const bool v1 = std::to_integer<unsigned>(body[0]) == 1;
            Reader r(body, v1 ? 92 : 76);
            t.width = r.be16();
            r.skip(2);
            t.height = r.be16();
        } else if (name == "mdia") {
            boxes(body, [&](uint32_t mtype, Bytes mbody) {
                const auto mname = fourccText(mtype);
                if (mname == "mdhd" && mbody.size() >= 24) {
                    const bool v1 = std::to_integer<unsigned>(mbody[0]) == 1;
                    Reader r(mbody, v1 ? 20 : 12);
                    t.timescale = r.be32();
                    t.duration = v1 ? r.be64() : r.be32();
                } else if (mname == "hdlr" && mbody.size() >= 12) {
                    Reader r(mbody, 8);
                    const auto kind = fourccText(r.be32());
                    t.video = kind == "vide";
                    t.audio = kind == "soun";
                } else if (mname == "minf") {
                    boxes(mbody, [&](uint32_t ftype, Bytes fbody) {
                        if (fourccText(ftype) != "stbl") return;
                        boxes(fbody, [&](uint32_t stype, Bytes sbody) {
                            const auto sname = fourccText(stype);
                            if (sname == "stsd") sampleDescription(sbody, t);
                            else if (sname == "stts") timeToSample(sbody, t);
                        });
                    });
                }
            });
        }
    });
    if (t.video || t.audio) tracks.push_back(std::move(t));
}

std::string tagText(Bytes data) {
    // A `data` box: version and flags (the flags name the type), a locale, then the value.
    Reader r(data);
    const auto kind = r.be32() & 0xFFFFFF;
    r.skip(4);
    const auto value = r.take(r.left());
    if (kind != 1 && kind != 0) return {};
    return clean(view(value));
}

void ilst(Bytes items, Facts& facts) {
    boxes(items, [&](uint32_t type, Bytes body) {
        Bytes data;
        boxes(body, [&](uint32_t inner, Bytes content) {
            if (fourccText(inner) == "data" && data.empty()) data = content;
        });
        if (data.size() < 8) return;
        const auto name = fourccText(type);
        auto& t = facts.tags;
        const auto kind = static_cast<uint32_t>(std::to_integer<unsigned>(data[1]) << 16 | std::to_integer<unsigned>(data[2]) << 8 |
                                                std::to_integer<unsigned>(data[3]));
        if (name == "\xA9nam") t.title = tagText(data);
        else if (name == "\xA9" "ART") t.artist = tagText(data);
        else if (name == "\xA9" "alb") t.album = tagText(data);
        else if (name == "aART") t.albumArtist = tagText(data);
        else if (name == "\xA9wrt") t.composer = tagText(data);
        else if (name == "\xA9gen") t.genre = tagText(data);
        else if (name == "\xA9" "day") t.year = tagText(data).substr(0, 4);
        else if (name == "\xA9" "cmt" || name == "desc") { if (t.comment.empty()) t.comment = tagText(data); }
        else if (name == "trkn" && data.size() >= 16) {
            Reader r(data, 10);
            const auto n = r.be16(), of = r.be16();
            if (n) t.track = of ? digits(n) + "/" + digits(of) : digits(n);
        } else if (name == "covr" && (kind == 13 || kind == 14) && data.size() > 24 && data.size() - 8 <= Limits::cover) {
            facts.cover.assign(data.begin() + 8, data.end());
        }
    });
}

void metadata(Bytes b, Facts& facts, int depth) {
    if (depth > 6) return;
    boxes(b, [&](uint32_t type, Bytes body) {
        const auto name = fourccText(type);
        if (name == "udta") metadata(body, facts, depth + 1);
        else if (name == "meta") {
            // ISO files give `meta` a version and flags; QuickTime's has none.
            metadata(body.size() >= 8 && fourccText(Reader(body, 4).be32()) == "hdlr" ? body : (body.size() > 4 ? body.subspan(4) : Bytes{}),
                     facts, depth + 1);
        } else if (name == "ilst") ilst(body, facts);
        else if (name == "\xA9nam" && body.size() > 4 && facts.tags.title.empty()) {   // QuickTime's plain text atoms
            facts.tags.title = clean(view(body.subspan(4)));
        }
    });
}

std::string brandName(std::string_view brand) {
    if (brand == "M4A ") return "M4A";
    if (brand == "M4B ") return "M4B";
    if (brand == "M4V " || brand == "M4VH" || brand == "M4VP") return "M4V";
    if (brand == "qt  ") return "QuickTime";
    if (brand.starts_with("3gp") || brand.starts_with("3gg")) return "3GPP";
    if (brand.starts_with("3g2")) return "3GPP2";
    return "MP4";
}
}

void mp4(const IByteStream& stream, Facts& facts) {
    facts.container = "MP4";
    uint64_t at = 0;
    const uint64_t total = stream.size();
    for (int count = 0; count < 512 && at + 8 <= total; ++count) {
        const auto header = readAt(stream, at, 16);
        Reader r(header);
        uint64_t size = r.be32();
        const auto type = fourccText(r.be32());
        uint64_t headerSize = 8;
        if (size == 1) { size = r.be64(); headerSize = 16; }
        else if (size == 0) size = total - at;
        if (r.bad() || size < headerSize || size > total - at) break;
        if (type == "ftyp" && size >= headerSize + 4) {
            const auto brand = readAt(stream, at + headerSize, 4);
            facts.container = brandName(view(brand));
        } else if (type == "moov" && size - headerSize <= maxMoov) {
            const auto moov = readAt(stream, at + headerSize, static_cast<size_t>(size - headerSize));
            std::vector<Track> tracks;
            uint64_t movieDuration = 0, timescale = 0;
            boxes(moov, [&](uint32_t boxType, Bytes body) {
                const auto name = fourccText(boxType);
                if (name == "mvhd" && body.size() >= 28) {
                    const bool v1 = std::to_integer<unsigned>(body[0]) == 1;
                    Reader m(body, v1 ? 20 : 12);
                    timescale = m.be32();
                    movieDuration = v1 ? m.be64() : m.be32();
                } else if (name == "trak") track(body, tracks);
            });
            metadata(moov, facts, 0);
            if (timescale && movieDuration) facts.duration = static_cast<double>(movieDuration) / static_cast<double>(timescale);
            for (const auto& t : tracks) {
                if (t.video && !facts.video) {
                    facts.video = true;
                    facts.width = t.width;
                    facts.height = t.height;
                    facts.videoCodec = t.codec;
                    if (t.timescale && t.duration && t.samples)
                        facts.frameRate = static_cast<double>(t.samples) * t.timescale / static_cast<double>(t.duration);
                    if (facts.duration == 0 && t.timescale) facts.duration = static_cast<double>(t.duration) / t.timescale;
                } else if (t.audio && !facts.audio) {
                    facts.audio = true;
                    facts.audioCodec = t.codec;
                    facts.channels = t.channels;
                    facts.sampleRate = t.sampleRate;
                    facts.bitsPerSample = t.bits;
                    if (facts.duration == 0 && t.timescale) facts.duration = static_cast<double>(t.duration) / t.timescale;
                }
            }
            break;   // the movie box is the last thing to learn from
        }
        at += size;
    }
}

// ---- Matroska and WebM --------------------------------------------------------------------------------------------
namespace {
struct Element {
    uint64_t id{}, size{};
    Bytes body;
};
// Calls visit(element) for each element in `b`; an unknown size runs to the end.
template<class Visit>
void elements(Bytes b, Visit&& visit) {
    Reader r(b);
    while (r.left() >= 2 && !r.bad()) {
        const auto first = r.u8();
        if (!first) return;
        const int idLength = std::countl_zero(static_cast<unsigned char>(first)) + 1;
        if (idLength > 4) return;
        uint64_t id = first;
        for (int i = 1; i < idLength; ++i) id = (id << 8) | r.u8();
        const auto sizeFirst = r.u8();
        if (!sizeFirst) return;
        const int sizeLength = std::countl_zero(static_cast<unsigned char>(sizeFirst)) + 1;
        uint64_t size = sizeFirst & (0xFFu >> sizeLength);
        bool unknown = size == (0xFFu >> sizeLength);
        for (int i = 1; i < sizeLength; ++i) {
            const auto c = r.u8();
            size = (size << 8) | c;
            if (c != 0xFF) unknown = false;
        }
        if (r.bad()) return;
        if (unknown || size > r.left()) size = r.left();
        visit(Element{id, size, r.take(size)});
    }
}
uint64_t unsignedOf(Bytes b) noexcept {
    uint64_t n = 0;
    for (const auto c : b.first(std::min<size_t>(b.size(), 8))) n = (n << 8) | std::to_integer<unsigned>(c);
    return n;
}
double floatOf(Bytes b) noexcept {
    if (b.size() == 4) {
        const auto n = static_cast<uint32_t>(unsignedOf(b));
        float f;
        std::memcpy(&f, &n, 4);
        return f;
    }
    if (b.size() == 8) {
        const auto n = unsignedOf(b);
        double d;
        std::memcpy(&d, &n, 8);
        return d;
    }
    return 0;
}
std::string matroskaCodec(std::string_view id) {
    if (id.starts_with("V_MPEG4/ISO/AVC")) return "H.264";
    if (id.starts_with("V_MPEGH/ISO/HEVC")) return "H.265 (HEVC)";
    if (id == "V_VP8") return "VP8";
    if (id == "V_VP9") return "VP9";
    if (id == "V_AV1") return "AV1";
    if (id.starts_with("V_MPEG4/ISO")) return "MPEG-4 Visual";
    if (id == "V_MPEG2") return "MPEG-2";
    if (id == "V_MPEG1") return "MPEG-1";
    if (id.starts_with("V_THEORA")) return "Theora";
    if (id.starts_with("V_MS/VFW")) return "Video for Windows";
    if (id.starts_with("A_AAC")) return "AAC";
    if (id == "A_MPEG/L3") return "MP3";
    if (id == "A_MPEG/L2") return "MP2";
    if (id == "A_OPUS") return "Opus";
    if (id == "A_VORBIS") return "Vorbis";
    if (id == "A_FLAC") return "FLAC";
    if (id == "A_AC3") return "Dolby Digital";
    if (id == "A_EAC3") return "Dolby Digital Plus";
    if (id.starts_with("A_DTS")) return "DTS";
    if (id.starts_with("A_PCM")) return "PCM";
    if (id == "A_ALAC") return "ALAC";
    if (id == "A_TRUEHD") return "Dolby TrueHD";
    return std::string(id);
}
void simpleTag(Bytes b, Facts& facts, int depth) {
    std::string name, value;
    elements(b, [&](const Element& e) {
        if (e.id == 0x45A3) name = clean(view(e.body));
        else if (e.id == 0x4487) value = clean(view(e.body));
        else if (e.id == 0x67C8 && depth < 4) simpleTag(e.body, facts, depth + 1);
    });
    for (auto& c : name) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
    auto& t = facts.tags;
    if (value.empty()) return;
    if (name == "TITLE" && t.title.empty()) t.title = value;
    else if (name == "ARTIST" && t.artist.empty()) t.artist = value;
    else if (name == "ALBUM" && t.album.empty()) t.album = value;
    else if (name == "GENRE" && t.genre.empty()) t.genre = value;
    else if ((name == "DATE_RELEASED" || name == "DATE_RECORDED" || name == "DATE") && t.year.empty()) t.year = value.substr(0, 4);
    else if ((name == "COMMENT" || name == "DESCRIPTION" || name == "SYNOPSIS") && t.comment.empty()) t.comment = value;
    else if (name == "PART_NUMBER" && t.track.empty()) t.track = value;
    else if ((name == "COMPOSER" || name == "WRITTEN_BY") && t.composer.empty()) t.composer = value;
}
}

void matroska(const IByteStream& stream, Facts& facts) {
    facts.container = "Matroska";
    const auto head = readAt(stream, 0, Limits::head);
    bool haveVideo = false, haveAudio = false;
    double scale = 1'000'000, rawDuration = 0;
    elements(head, [&](const Element& top) {
        if (top.id == 0x1A45DFA3) {
            elements(top.body, [&](const Element& e) {
                if (e.id == 0x4282 && clean(view(e.body)) == "webm") facts.container = "WebM";
            });
        } else if (top.id == 0x18538067) {
            elements(top.body, [&](const Element& e) {
                if (e.id == 0x1549A966) {
                    elements(e.body, [&](const Element& i) {
                        if (i.id == 0x2AD7B1) scale = static_cast<double>(unsignedOf(i.body));
                        else if (i.id == 0x4489) rawDuration = floatOf(i.body);
                        else if (i.id == 0x7BA9 && facts.tags.title.empty()) facts.tags.title = clean(view(i.body));
                    });
                } else if (e.id == 0x1654AE6B) {
                    elements(e.body, [&](const Element& entry) {
                        if (entry.id != 0xAE) return;
                        unsigned kind = 0;
                        std::string codec;
                        UINT width = 0, height = 0;
                        double rate = 0, frame = 0;
                        uint32_t channels = 0, bits = 0;
                        elements(entry.body, [&](const Element& f) {
                            if (f.id == 0x83) kind = static_cast<unsigned>(unsignedOf(f.body));
                            else if (f.id == 0x86) codec = matroskaCodec(clean(view(f.body)));
                            else if (f.id == 0x23E383) { const auto ns = unsignedOf(f.body); if (ns) frame = 1e9 / static_cast<double>(ns); }
                            else if (f.id == 0xE0) {
                                elements(f.body, [&](const Element& v) {
                                    if (v.id == 0xB0) width = static_cast<UINT>(unsignedOf(v.body));
                                    else if (v.id == 0xBA) height = static_cast<UINT>(unsignedOf(v.body));
                                });
                            } else if (f.id == 0xE1) {
                                elements(f.body, [&](const Element& a) {
                                    if (a.id == 0xB5) rate = floatOf(a.body);
                                    else if (a.id == 0x9F) channels = static_cast<uint32_t>(unsignedOf(a.body));
                                    else if (a.id == 0x6264) bits = static_cast<uint32_t>(unsignedOf(a.body));
                                });
                            }
                        });
                        if (kind == 1 && !haveVideo) {
                            haveVideo = true;
                            facts.video = true;
                            facts.width = width;
                            facts.height = height;
                            facts.frameRate = frame;
                            facts.videoCodec = codec;
                        } else if (kind == 2 && !haveAudio) {
                            haveAudio = true;
                            facts.audio = true;
                            facts.audioCodec = codec;
                            facts.sampleRate = static_cast<uint32_t>(rate);
                            facts.channels = channels;
                            facts.bitsPerSample = bits;
                        }
                    });
                } else if (e.id == 0x1254C367) {
                    elements(e.body, [&](const Element& tag) {
                        if (tag.id != 0x7373) return;
                        elements(tag.body, [&](const Element& s) { if (s.id == 0x67C8) simpleTag(s.body, facts, 0); });
                    });
                } else if (e.id == 0x1941A469 && facts.cover.empty()) {
                    elements(e.body, [&](const Element& file) {
                        if (file.id != 0x61A7) return;
                        std::string name, mime;
                        Bytes data;
                        elements(file.body, [&](const Element& f) {
                            if (f.id == 0x466E) name = clean(view(f.body));
                            else if (f.id == 0x4660) mime = clean(view(f.body));
                            else if (f.id == 0x465C) data = f.body;
                        });
                        if ((mime == "image/jpeg" || mime == "image/png" || mime == "image/webp") && data.size() >= 16 &&
                            data.size() <= Limits::cover && facts.cover.empty())
                            facts.cover.assign(data.begin(), data.end());
                    });
                }
            });
        }
    });
    if (rawDuration > 0) facts.duration = rawDuration * scale / 1e9;
}

// ---- ASF (WMV and WMA) --------------------------------------------------------------------------------------------
namespace {
constexpr uint8_t fileProperties[16]{0xA1, 0xDC, 0xAB, 0x8C, 0x47, 0xA9, 0xCF, 0x11, 0x8E, 0xE4, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65};
constexpr uint8_t streamProperties[16]{0x91, 0x07, 0xDC, 0xB7, 0xB7, 0xA9, 0xCF, 0x11, 0x8E, 0xE6, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65};
constexpr uint8_t contentDescription[16]{0x33, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11, 0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C};
constexpr uint8_t extendedContent[16]{0x40, 0xA4, 0xD0, 0xD2, 0x07, 0xE3, 0xD2, 0x11, 0x97, 0xF0, 0x00, 0xA0, 0xC9, 0x5E, 0xA8, 0x50};
constexpr uint8_t audioStream[16]{0x40, 0x9E, 0x69, 0xF8, 0x4D, 0x5B, 0xCF, 0x11, 0xA8, 0xFD, 0x00, 0x80, 0x5F, 0x5C, 0x44, 0x2B};
constexpr uint8_t videoStream[16]{0xC0, 0xEF, 0x19, 0xBC, 0x4D, 0x5B, 0xCF, 0x11, 0xA8, 0xFD, 0x00, 0x80, 0x5F, 0x5C, 0x44, 0x2B};

bool guidIs(Bytes b, const uint8_t (&guid)[16]) noexcept {
    return b.size() >= 16 && std::memcmp(b.data(), guid, 16) == 0;
}
std::string wideString(Reader& r, size_t bytes) { return fromUtf16(r.take(bytes), false); }
}

void asf(const IByteStream& stream, Facts& facts) {
    facts.container = "ASF";
    const auto head = readAt(stream, 0, Limits::head);
    Reader r(head);
    r.skip(16);
    const auto headerSize = r.le64();
    const auto count = r.le32();
    r.skip(2);
    if (r.bad()) return;
    const size_t end = static_cast<size_t>(std::min<uint64_t>(headerSize, head.size()));
    double play = 0, preroll = 0;
    for (uint32_t i = 0; i < count && i < 256 && r.pos() + 24 <= end; ++i) {
        const auto id = r.take(16);
        const auto size = r.le64();
        if (size < 24 || size - 24 > end - r.pos()) break;
        Reader body(r.take(size - 24));
        if (guidIs(id, fileProperties) && body.size() >= 80) {
            body.skip(40);
            play = static_cast<double>(body.le64());
            body.skip(8);
            preroll = static_cast<double>(body.le64());
        } else if (guidIs(id, streamProperties) && body.size() >= 54) {
            const auto type = body.take(16);
            body.skip(16 + 8);
            const auto dataLength = body.le32();
            body.skip(4 + 2 + 4);
            const auto data = body.take(std::min<size_t>(dataLength, body.left()));
            Reader d(data);
            if (guidIs(type, videoStream) && data.size() >= 31 && !facts.video) {
                facts.video = true;
                facts.width = d.le32();
                facts.height = d.le32();
                d.skip(1 + 2 + 16);
                const auto compression = d.be32();
                facts.videoCodec = videoFourccName(fourccText(compression));
            } else if (guidIs(type, audioStream) && data.size() >= 16 && !facts.audio) {
                facts.audio = true;
                const auto tag = d.le16();
                facts.channels = d.le16();
                facts.sampleRate = d.le32();
                d.skip(6);
                facts.bitsPerSample = d.le16();
                facts.audioCodec = audioTagName(tag);
            }
        } else if (guidIs(id, contentDescription) && body.size() >= 10) {
            const auto titleLength = body.le16(), authorLength = body.le16(), copyrightLength = body.le16(),
                       descriptionLength = body.le16(), ratingLength = body.le16();
            facts.tags.title = wideString(body, titleLength);
            facts.tags.artist = wideString(body, authorLength);
            body.skip(copyrightLength);
            facts.tags.comment = wideString(body, descriptionLength);
            (void)ratingLength;
        } else if (guidIs(id, extendedContent) && body.size() >= 2) {
            const auto n = body.le16();
            for (uint16_t k = 0; k < n && k < 256 && !body.bad(); ++k) {
                const auto nameLength = body.le16();
                const auto name = fromUtf16(body.take(nameLength), false);
                const auto valueType = body.le16();
                const auto valueLength = body.le16();
                const auto value = body.take(valueLength);
                if (body.bad()) break;
                const auto text = [&] {
                    if (valueType == 0) return fromUtf16(value, false);
                    Reader v(value);
                    if (valueType == 3) return digits(v.le32());
                    if (valueType == 4) return digits(v.le64());
                    if (valueType == 5) return digits(v.le16());
                    return std::string();
                };
                auto& t = facts.tags;
                if (name == "WM/AlbumTitle") t.album = text();
                else if (name == "WM/AlbumArtist") t.albumArtist = text();
                else if (name == "WM/Genre") t.genre = text();
                else if (name == "WM/Year") t.year = text().substr(0, 4);
                else if (name == "WM/TrackNumber" || name == "WM/Track") { if (t.track.empty()) t.track = text(); }
                else if (name == "WM/Composer") t.composer = text();
                else if (name == "WM/Picture" && valueType == 1 && facts.cover.empty() && value.size() > 32) {
                    Reader p(value, 1);
                    const auto pictureSize = p.le32();
                    while (p.left() >= 2 && p.le16() != 0) {}   // the media type
                    while (p.left() >= 2 && p.le16() != 0) {}   // the description
                    const auto data = p.take(pictureSize);
                    if (!p.bad() && pictureSize >= 16 && pictureSize <= Limits::cover) facts.cover.assign(data.begin(), data.end());
                }
            }
        }
    }
    if (play > 0) facts.duration = std::max(0.0, play / 1e7 - preroll / 1000.0);
}

// ---- AVI ----------------------------------------------------------------------------------------------------------
namespace {
// Walks RIFF chunks; a LIST is passed to `visit` with its form type as `id` and the chunks after the type as body.
template<class Visit>
void riff(Bytes b, Visit&& visit) {
    Reader r(b);
    while (r.left() >= 8 && !r.bad()) {
        const auto id = std::string(r.text(4));
        const uint64_t size = r.le32();
        if (size > r.left()) break;
        const auto body = r.take(size);
        r.skip(size & 1);
        visit(id, body);
    }
}
}

void avi(const IByteStream& stream, Facts& facts) {
    facts.container = "AVI";
    const auto head = readAt(stream, 0, Limits::head);
    if (head.size() < 12) return;
    uint32_t microseconds = 0, frames = 0;
    riff(Bytes(head).subspan(12), [&](const std::string& id, Bytes body) {
        if (id != "LIST" || body.size() < 4) return;
        const auto form = view(body.first(4));
        if (form == "hdrl") {
            riff(body.subspan(4), [&](const std::string& hid, Bytes hbody) {
                if (hid == "avih" && hbody.size() >= 40) {
                    Reader r(hbody);
                    microseconds = r.le32();
                    r.skip(12);
                    frames = r.le32();
                    r.skip(12);
                    facts.width = r.le32();
                    facts.height = r.le32();
                } else if (hid == "LIST" && hbody.size() >= 4 && view(hbody.first(4)) == "strl") {
                    std::string type, handler;
                    riff(hbody.subspan(4), [&](const std::string& sid, Bytes sbody) {
                        if (sid == "strh" && sbody.size() >= 8) {
                            type = std::string(view(sbody.first(4)));
                            handler = std::string(view(sbody.subspan(4, 4)));
                        } else if (sid == "strf") {
                            Reader r(sbody);
                            if (type == "vids" && sbody.size() >= 20) {
                                r.skip(4);
                                const auto w = r.le32(), h = r.le32();
                                r.skip(4);
                                const auto compression = std::string(r.text(4));
                                if (!facts.video) {
                                    facts.video = true;
                                    if (!facts.width) facts.width = w;
                                    if (!facts.height) facts.height = h;
                                    facts.videoCodec = videoFourccName(compression.empty() || compression[0] == '\0' ? handler : compression);
                                }
                            } else if (type == "auds" && sbody.size() >= 16 && !facts.audio) {
                                facts.audio = true;
                                const auto tag = r.le16();
                                facts.channels = r.le16();
                                facts.sampleRate = r.le32();
                                r.skip(6);
                                facts.bitsPerSample = r.le16();
                                facts.audioCodec = audioTagName(tag);
                            }
                        }
                    });
                }
            });
        } else if (form == "INFO") {
            riff(body.subspan(4), [&](const std::string& key, Bytes value) {
                const auto text = clean(view(value).substr(0, view(value).find('\0')));
                if (key == "INAM") facts.tags.title = text;
                else if (key == "IART") facts.tags.artist = text;
                else if (key == "IPRD") facts.tags.album = text;
                else if (key == "ICMT") facts.tags.comment = text;
                else if (key == "IGNR") facts.tags.genre = text;
                else if (key == "ICRD") facts.tags.year = text.substr(0, 4);
            });
        }
    });
    if (microseconds && frames) {
        facts.duration = static_cast<double>(frames) * microseconds / 1e6;
        facts.frameRate = 1e6 / microseconds;
    }
}

// ---- FLV ----------------------------------------------------------------------------------------------------------
namespace {
// One AMF0 value: numbers, booleans and strings are kept; objects and arrays are walked so the reader stays in step.
struct Amf {
    double number{};
    std::string text;
    bool isNumber{}, isText{}, isBool{};
};
std::optional<Amf> amfValue(Reader& r, int depth, std::vector<std::pair<std::string, Amf>>* fields = nullptr) {
    if (depth > 4) return std::nullopt;
    const auto type = r.u8();
    Amf v;
    switch (type) {
    case 0: {
        const auto n = r.be64();
        std::memcpy(&v.number, &n, 8);
        v.isNumber = true;
        break;
    }
    case 1: v.number = r.u8() ? 1 : 0; v.isBool = true; break;
    case 2: v.text = clean(r.text(r.be16())); v.isText = true; break;
    case 3: case 8: {
        if (type == 8) r.be32();
        for (int i = 0; i < 256 && !r.bad(); ++i) {
            const auto name = std::string(r.text(r.be16()));
            if (name.empty() && r.left() >= 1 && std::to_integer<unsigned>(r.all()[r.pos()]) == 9) { r.u8(); break; }
            const auto value = amfValue(r, depth + 1);
            if (!value) return std::nullopt;
            if (fields) fields->emplace_back(name, *value);
        }
        break;
    }
    case 10: {
        const auto n = r.be32();
        for (uint32_t i = 0; i < n && i < 1024 && !r.bad(); ++i) if (!amfValue(r, depth + 1)) return std::nullopt;
        break;
    }
    case 11: r.skip(10); break;
    case 5: case 6: break;
    default: return std::nullopt;
    }
    if (r.bad()) return std::nullopt;
    return v;
}
}

void flv(const IByteStream& stream, Facts& facts) {
    facts.container = "FLV";
    const auto head = readAt(stream, 0, 256 * 1024);
    Reader r(head);
    r.skip(4);
    const auto flags = r.u8();
    const auto offset = r.be32();
    facts.audio = (flags & 4) != 0;
    facts.video = (flags & 1) != 0;
    r.seek(offset);
    r.skip(4);
    for (int tag = 0; tag < 8 && r.left() >= 11 && !r.bad(); ++tag) {
        const auto type = r.u8();
        const auto size = r.be24();
        r.skip(7);
        const auto body = r.take(size);
        r.skip(4);
        if (r.bad()) break;
        if (type != 18) continue;
        Reader b(body);
        const auto name = amfValue(b, 0);
        if (!name || name->text != "onMetaData") continue;
        std::vector<std::pair<std::string, Amf>> fields;
        amfValue(b, 0, &fields);
        for (const auto& [key, value] : fields) {
            if (key == "duration" && value.isNumber) facts.duration = value.number;
            else if (key == "width" && value.isNumber) facts.width = static_cast<UINT>(value.number);
            else if (key == "height" && value.isNumber) facts.height = static_cast<UINT>(value.number);
            else if (key == "framerate" && value.isNumber) facts.frameRate = value.number;
            else if (key == "audiosamplerate" && value.isNumber) facts.sampleRate = static_cast<uint32_t>(value.number);
            else if (key == "audiochannels" && value.isNumber) facts.channels = static_cast<uint32_t>(value.number);
            else if (key == "stereo" && value.isBool && !facts.channels) facts.channels = value.number ? 2 : 1;
            else if (key == "videocodecid") {
                const auto id = value.isNumber ? static_cast<int>(value.number) : 0;
                facts.videoCodec = id == 7 ? "H.264" : id == 2 ? "Sorenson H.263" : id == 4 ? "VP6" : id == 12 ? "H.265 (HEVC)" : "";
            } else if (key == "audiocodecid") {
                const auto id = value.isNumber ? static_cast<int>(value.number) : 0;
                facts.audioCodec = id == 10 ? "AAC" : id == 2 ? "MP3" : id == 1 ? "ADPCM" : id == 0 || id == 3 ? "PCM" : "";
            } else if (key == "title" && value.isText) facts.tags.title = value.text;
            else if (key == "artist" && value.isText) facts.tags.artist = value.text;
        }
        break;
    }
}
}
