#include "t_media_fixtures.h"
#include "media.h"

// MediaHandler: the container parsers (WAV, MP3, FLAC, Ogg, MP4, Matroska, AVI), detection, the drawn page and its
// controls. Every file is built in memory. The parsers never decode anything, so none of this needs a codec; what
// Windows can play is checked in t_media_play.cpp.
namespace {
using namespace tests;
using namespace tests::fixture;

constexpr UINT crimson = 0xc8283c;

media::Facts factsOf(const Buffer& file, const std::string& ext) {
    const auto stream = take(IByteStream::fromMemory(file));
    return take(media::readFacts(*stream, ext));
}
bool near(double actual, double expected, double tolerance = 0.01) { return std::abs(actual - expected) <= tolerance; }
bool hasControl(const PreviewPage& page, ControlKind kind) {
    return std::ranges::any_of(page.controls, [&](const PreviewControl& c) { return c.kind == kind; });
}
std::wstring detail(const Properties& p, std::wstring_view label) {
    for (const auto& [key, value] : p.details)
        if (key == label) return value;
    return L"<missing>";
}
bool isPng(const Buffer& b) { return b.size() > 8 && std::memcmp(b.data(), "\x89PNG", 4) == 0; }

// Pretends to be a Windows N edition for the lifetime of the object.
struct WithoutMediaFoundation {
    WithoutMediaFoundation() { media::pretendUnavailable(true); }
    ~WithoutMediaFoundation() { media::pretendUnavailable(false); }
    WithoutMediaFoundation(const WithoutMediaFoundation&) = delete;
    WithoutMediaFoundation& operator=(const WithoutMediaFoundation&) = delete;
};

Buffer taggedMp3(bool withCover) {
    std::vector<Buffer> frames{id3Text("TIT2", "Night Drive"), id3Text("TPE1", "The Testers"), id3Text("TALB", "Fixtures"),
                               id3Text("TRCK", "4/12"), id3Text("TCON", "(17)"), id3Text("TYER", "1999"),
                               id3Text("TPE2", "Various"), id3Text("TCOM", "A. Composer")};
    if (withCover) frames.push_back(id3Picture(solidPng(64, 64, crimson)));
    return cat(id3Tag(frames), mp3Frames(10));
}

// ---- parsers -----------------------------------------------------------------------------------------------------------
EVE_TEST(media_wav_facts_and_tags) {
    const auto file = wavFile({.rate = 22050, .channels = 1, .seconds = 1.0},
                              {{"INAM", "Sine"}, {"IART", "Tester"}, {"IPRD", "Tones"}, {"ICRD", "2024-05-01"},
                               {"IGNR", "Test"}, {"ICMT", "440 Hz"}, {"ITRK", "3"}});
    const auto f = factsOf(file, ".wav");
    CHECK_EQ(f.container, "WAV");
    CHECK(f.audio && !f.video);
    CHECK_EQ(f.audioCodec, "PCM");
    CHECK_EQ(f.sampleRate, 22050u);
    CHECK_EQ(f.channels, 1u);
    CHECK_EQ(f.bitsPerSample, 16u);
    CHECK(near(f.duration, 1.0));
    CHECK_EQ(f.bitrate, uint64_t{22050} * 16);
    CHECK_EQ(f.tags.title, "Sine");
    CHECK_EQ(f.tags.artist, "Tester");
    CHECK_EQ(f.tags.album, "Tones");
    CHECK_EQ(f.tags.year, "2024");
    CHECK_EQ(f.tags.genre, "Test");
    CHECK_EQ(f.tags.comment, "440 Hz");
    CHECK_EQ(f.tags.track, "3");
    const auto stereo = factsOf(wavFile({.rate = 44100, .channels = 2, .seconds = 0.5}), ".wav");
    CHECK_EQ(stereo.channels, 2u);
    CHECK(near(stereo.duration, 0.5));
}

EVE_TEST(media_mp3_tags_cover_and_length) {
    const auto f = factsOf(taggedMp3(true), ".mp3");
    CHECK_EQ(f.container, "MP3");
    CHECK_EQ(f.audioCodec, "MP3");
    CHECK_EQ(f.sampleRate, 44100u);
    CHECK_EQ(f.channels, 2u);
    CHECK_EQ(f.tags.title, "Night Drive");
    CHECK_EQ(f.tags.artist, "The Testers");
    CHECK_EQ(f.tags.album, "Fixtures");
    CHECK_EQ(f.tags.albumArtist, "Various");
    CHECK_EQ(f.tags.composer, "A. Composer");
    CHECK_EQ(f.tags.track, "4/12");
    CHECK_EQ(f.tags.genre, "Rock");   // "(17)" is an ID3v1 genre number
    CHECK_EQ(f.tags.year, "1999");
    CHECK(isPng(f.cover));
    // Ten 417-byte frames at 128 kbit/s.
    CHECK(near(f.duration, 10 * 417 * 8.0 / 128000, 0.005));
    CHECK_EQ(f.bitrate, uint64_t{128000});
    CHECK(factsOf(taggedMp3(false), ".mp3").cover.empty());
}

EVE_TEST(media_mp3_id3v1_and_untagged) {
    Buffer file = mp3Frames(6);
    Buffer v1(128, std::byte{0});
    std::memcpy(v1.data(), "TAG", 3);
    std::memcpy(v1.data() + 3, "Old Title", 9);
    std::memcpy(v1.data() + 33, "Old Artist", 10);
    v1[127] = std::byte{13};   // Pop
    addBytes(file, v1);
    const auto f = factsOf(file, ".mp3");
    CHECK_EQ(f.tags.title, "Old Title");
    CHECK_EQ(f.tags.artist, "Old Artist");
    CHECK_EQ(f.tags.genre, "Pop");
    const auto bare = factsOf(mp3Frames(6), ".mp3");
    CHECK(bare.tags.title.empty() && bare.cover.empty());
    CHECK_EQ(bare.sampleRate, 44100u);
}

EVE_TEST(media_flac_facts_tags_and_cover) {
    const auto file = flacFile(48000, 2, 24, 48000 * 90, {{"TITLE", "Lossless"}, {"artist", "Tester"}, {"DATE", "2020-01-02"},
                                                        {"TRACKNUMBER", "7"}},
                               solidPng(32, 32, crimson));
    const auto f = factsOf(file, ".flac");
    CHECK_EQ(f.container, "FLAC");
    CHECK_EQ(f.sampleRate, 48000u);
    CHECK_EQ(f.channels, 2u);
    CHECK_EQ(f.bitsPerSample, 24u);
    CHECK(near(f.duration, 90.0));
    CHECK_EQ(f.tags.title, "Lossless");
    CHECK_EQ(f.tags.artist, "Tester");   // keys are case-insensitive
    CHECK_EQ(f.tags.year, "2020");
    CHECK_EQ(f.tags.track, "7");
    CHECK(isPng(f.cover));
    CHECK(factsOf(flacFile(44100, 1, 16, 44100), ".flac").cover.empty());
}

EVE_TEST(media_ogg_opus_facts) {
    const auto f = factsOf(opusFile(3.0, 2, {{"TITLE", "Opus Piece"}, {"ARTIST", "Tester"}}), ".opus");
    CHECK_EQ(f.container, "Ogg");
    CHECK_EQ(f.audioCodec, "Opus");
    CHECK_EQ(f.channels, 2u);
    CHECK(near(f.duration, 3.0, 0.001));   // the last page's granule position, less the pre-skip
    CHECK_EQ(f.tags.title, "Opus Piece");
    CHECK_EQ(f.tags.artist, "Tester");
    // The header records the rate of the source (8 kHz here); the sound itself is always 48 kHz.
    auto narrow = opusFile(3.0, 2, {});
    for (size_t i = 0; i < 4; ++i) narrow[40 + i] = static_cast<std::byte>((8000u >> (8 * i)) & 0xFFu);
    CHECK_EQ(factsOf(narrow, ".opus").sampleRate, 48000u);
}

// Two logical streams share the file: the first one (the picture) says what the file is, the second one adds its sound,
// and the length is the longest of the two.
EVE_TEST(media_ogg_theora_video_with_sound) {
    const auto f = factsOf(theoraVideoFile(320, 240, 25, 100, 44100, 44100 * 4 + 4410, {{"TITLE", "Clip"}}), ".ogv");
    CHECK_EQ(f.container, "Ogg");
    CHECK(f.video && f.audio);
    CHECK_EQ(f.videoCodec, "Theora");
    CHECK_EQ(f.width, 320u);
    CHECK_EQ(f.height, 240u);
    CHECK(near(f.frameRate, 25.0));
    CHECK_EQ(f.audioCodec, "Vorbis");
    CHECK_EQ(f.sampleRate, 44100u);
    CHECK_EQ(f.channels, 2u);
    CHECK(near(f.duration, 4.1, 0.001));
    CHECK_EQ(f.tags.title, "Clip");
    // 100 frames at 25 a second, counted from the key frame bits of the granule position, when the sound says nothing.
    CHECK(near(factsOf(theoraVideoFile(320, 240, 25, 100, 44100, 0, {}), ".ogv").duration, 4.0, 0.001));
}

EVE_TEST(media_midi_length_follows_the_tempo_changes) {
    const Buffer noteOn{std::byte{0x90}, std::byte{60}, std::byte{90}};
    const Buffer noteOff{std::byte{60}, std::byte{0}};   // running status: the status byte is left out
    // 96 ticks to the quarter note and the default 120 beats a minute: 384 ticks are two seconds.
    auto f = factsOf(midiFile(96, {{0, noteOn}, {96, noteOff}, {288, midiEnd()}}), ".mid");
    CHECK_EQ(f.container, "MIDI");
    CHECK_EQ(f.audioCodec, "MIDI");
    CHECK(near(f.duration, 2.0, 0.001));
    // 192 ticks at 250,000 µs to the quarter note (half a second), then 192 ticks at a second to the quarter note (two).
    f = factsOf(midiFile(96, {{0, midiTempo(250000)}, {192, midiTempo(1000000)}, {192, midiEnd()}}), ".midi");
    CHECK(near(f.duration, 2.5, 0.001));
    // SMPTE time: 25 frames a second and 40 ticks to the frame.
    f = factsOf(midiFile(static_cast<uint16_t>(((256 - 25) << 8) | 40), {{0, noteOn}, {2000, midiEnd()}}), ".mid");
    CHECK(near(f.duration, 2.0, 0.001));
    // No track, no length; the file is still a MIDI file.
    f = factsOf(midiFile(96, {}), ".mid");
    CHECK_EQ(f.container, "MIDI");
    CHECK(f.duration == 0);
}

EVE_TEST(media_small_audio_formats_are_timed_from_their_headers) {
    auto f = factsOf(amrFile(50), ".amr");
    CHECK_EQ(f.container, "AMR");
    CHECK_EQ(f.sampleRate, 8000u);
    CHECK_EQ(f.channels, 1u);
    CHECK(near(f.duration, 1.0, 0.001));
    f = factsOf(amrFile(100, true), ".awb");
    CHECK_EQ(f.sampleRate, 16000u);
    CHECK(near(f.duration, 2.0, 0.001));
    f = factsOf(adtsFrames(43), ".aac");
    CHECK_EQ(f.container, "AAC");
    CHECK_EQ(f.sampleRate, 44100u);
    CHECK_EQ(f.channels, 2u);
    CHECK(near(f.duration, 43 * 1024.0 / 44100, 0.001));
    f = factsOf(ac3File(16000), ".ac3");
    CHECK_EQ(f.audioCodec, "Dolby Digital");
    CHECK_EQ(f.sampleRate, 44100u);
    CHECK_EQ(f.channels, 3u);
    CHECK_EQ(f.bitrate, uint64_t{128000});
    CHECK(near(f.duration, 1.0, 0.001));
    f = factsOf(wavpackFile(44100, false, 88200), ".wv");
    CHECK_EQ(f.container, "WavPack");
    CHECK_EQ(f.sampleRate, 44100u);
    CHECK_EQ(f.channels, 2u);
    CHECK_EQ(f.bitsPerSample, 16u);
    CHECK(near(f.duration, 2.0, 0.001));
    CHECK_EQ(factsOf(wavpackFile(8000, true, 8000), ".wv").channels, 1u);
    f = factsOf(ttaFile(48000, 2, 24, 96000), ".tta");
    CHECK_EQ(f.container, "True Audio");
    CHECK_EQ(f.sampleRate, 48000u);
    CHECK_EQ(f.bitsPerSample, 24u);
    CHECK(near(f.duration, 2.0, 0.001));
}

// MPEG audio layer II is not an MP3, and the file says so.
EVE_TEST(media_mpeg_audio_layer_two_is_named_as_such) {
    Buffer file;
    for (int i = 0; i < 6; ++i) {
        for (const int b : {0xFF, 0xFD, 0x80, 0x00}) file.push_back(static_cast<std::byte>(b));   // layer II, 44.1 kHz, 128 kbit/s
        addZeros(file, 413);
    }
    const auto f = factsOf(file, ".mp2");
    CHECK_EQ(f.audioCodec, "MP2");
    CHECK_EQ(f.container, "MP2");
    CHECK_EQ(f.sampleRate, 44100u);
}

EVE_TEST(media_mp4_video_facts) {
    const auto file = mp4File("isom", 10.0,
                              {{.video = true, .format = "avc1", .width = 640, .height = 360, .timescale = 24000,
                                .duration = 240000, .samples = 240},
                               {.video = false, .format = "mp4a", .channels = 2, .sampleRate = 48000, .timescale = 48000,
                                .duration = 480000}},
                              cat(mp4Text("\xA9nam", "Short Film"), mp4Text("\xA9" "ART", "Director"),
                                  mp4Text("\xA9" "day", "2021-06-01")));
    const auto f = factsOf(file, ".mp4");
    CHECK_EQ(f.container, "MP4");
    CHECK(f.video && f.audio);
    CHECK_EQ(f.width, 640u);
    CHECK_EQ(f.height, 360u);
    CHECK_EQ(f.videoCodec, "H.264");
    CHECK_EQ(f.audioCodec, "AAC");
    CHECK_EQ(f.channels, 2u);
    CHECK_EQ(f.sampleRate, 48000u);
    CHECK(near(f.duration, 10.0));
    CHECK(near(f.frameRate, 24.0));
    CHECK_EQ(f.tags.title, "Short Film");
    CHECK_EQ(f.tags.artist, "Director");
    CHECK_EQ(f.tags.year, "2021");
    // Other sample entries name their codec.
    CHECK_EQ(factsOf(mp4File("isom", 1, {{.format = "hvc1"}}), ".mp4").videoCodec, "H.265 (HEVC)");
    CHECK_EQ(factsOf(mp4File("isom", 1, {{.format = "av01"}}), ".mp4").videoCodec, "AV1");
    CHECK_EQ(factsOf(mp4File("qt  ", 1, {{.format = "jpeg"}}), ".mov").container, "QuickTime");
}

EVE_TEST(media_mp4_audio_cover_and_brand) {
    const auto file = mp4File("M4A ", 200.0, {{.video = false, .format = "alac", .channels = 2, .sampleRate = 44100,
                                               .timescale = 44100, .duration = 200 * 44100}},
                              cat(mp4Text("\xA9nam", "Track"), mp4Text("\xA9" "alb", "Record"), mp4Cover(solidPng(48, 48, crimson))));
    const auto f = factsOf(file, ".m4a");
    CHECK_EQ(f.container, "M4A");
    CHECK(f.audio && !f.video);
    CHECK_EQ(f.audioCodec, "ALAC");
    CHECK_EQ(f.tags.album, "Record");
    CHECK(isPng(f.cover));
    CHECK(near(f.duration, 200.0));
}

EVE_TEST(media_matroska_and_webm_facts) {
    const auto file = matroskaFile("webm", 12.5,
                                   {{.video = true, .codec = "V_VP9", .width = 1280, .height = 720},
                                    {.video = false, .codec = "A_OPUS", .channels = 2, .rate = 48000}},
                                   "Clip");
    const auto f = factsOf(file, ".webm");
    CHECK_EQ(f.container, "WebM");
    CHECK(f.video && f.audio);
    CHECK_EQ(f.width, 1280u);
    CHECK_EQ(f.height, 720u);
    CHECK_EQ(f.videoCodec, "VP9");
    CHECK_EQ(f.audioCodec, "Opus");
    CHECK_EQ(f.sampleRate, 48000u);
    CHECK_EQ(f.channels, 2u);
    CHECK(near(f.duration, 12.5));
    CHECK_EQ(f.tags.title, "Clip");
    const auto mkv = factsOf(matroskaFile("matroska", 3.0, {{.codec = "V_MPEG4/ISO/AVC"}}), ".mkv");
    CHECK_EQ(mkv.container, "Matroska");
    CHECK_EQ(mkv.videoCodec, "H.264");
}

EVE_TEST(media_avi_facts) {
    const auto file = aviFile(320, 240, 250, 40000, "MJPG", true, {{"INAM", "Home Movie"}});
    const auto f = factsOf(file, ".avi");
    CHECK_EQ(f.container, "AVI");
    CHECK(f.video && f.audio);
    CHECK_EQ(f.width, 320u);
    CHECK_EQ(f.height, 240u);
    CHECK_EQ(f.videoCodec, "Motion JPEG");
    CHECK_EQ(f.audioCodec, "MP3");
    CHECK_EQ(f.sampleRate, 44100u);
    CHECK(near(f.duration, 10.0));
    CHECK(near(f.frameRate, 25.0));
    CHECK_EQ(f.tags.title, "Home Movie");
}

// ---- detection and small helpers ---------------------------------------------------------------------------------------
EVE_TEST(media_detection_follows_content_not_extension) {
    const std::pair<std::string, Buffer> samples[]{
        {".wav", wavFile()}, {".mp3", taggedMp3(false)}, {".flac", flacFile(44100, 2, 16, 44100)},
        {".ogg", opusFile(1, 2, {})}, {".mp4", mp4File("isom", 1, {{}})}, {".mkv", matroskaFile("matroska", 1, {{}})},
        {".avi", aviFile(16, 16, 1, 40000, "MJPG")}};
    for (const auto& [ext, file] : samples) {
        CHECK(media::recognised(file, ext));
        CHECK(media::recognised(file, ".bin"));   // the content decides
    }
    CHECK(!media::recognised(bytes("just some text, not media"), ".mp3"));
    CHECK(!media::recognised(bytes("PK\x03\x04 a zip archive"), ".mp4"));
    CHECK(!media::recognised(Buffer{}, ".wav"));
    CHECK(!media::recognised(Buffer(64, std::byte{0}), ".mkv"));
    Buffer wave = wavFile();
    std::memcpy(wave.data() + 8, "XXXX", 4);   // a RIFF file that is neither WAVE nor AVI
    CHECK(!media::recognised(wave, ".wav"));
}

EVE_TEST(media_never_playable_formats) {
    media::Facts f;
    f.container = "FLV";
    CHECK(media::neverPlayable(f, ".flv"));
    f = {};
    f.container = "MP4";
    f.videoCodec = "H.264";
    CHECK(!media::neverPlayable(f, ".mp4"));
    f.audioCodec = "Speex";
    CHECK(media::neverPlayable(f, ".mp4"));
    f = {};
    f.container = "Ogg";
    f.videoCodec = "Theora";
    CHECK(!media::neverPlayable(f, ".ogv"));   // Windows' "Web Media Extensions" decode it, so Media Foundation is asked
    f.videoCodec = "VP6";
    CHECK(media::neverPlayable(f, ".ogv"));
    f = {};
    f.container = "MIDI";
    CHECK(media::neverPlayable(f, ".mid"));
    for (const char* name : {"AIFF", "AIFF-C", "AU"}) {   // Media Foundation answers MF_E_UNSUPPORTED_BYTESTREAM_TYPE
        f = {};
        f.container = name;
        CHECK(media::neverPlayable(f, ".aiff"));
    }
    f = {};
    f.container = "WAV";
    f.audioCodec = "PCM";
    CHECK(!media::neverPlayable(f, ".wav"));
}

EVE_TEST(media_clock_text) {
    CHECK_EQ(media::clock(0), L"0:00");
    CHECK_EQ(media::clock(65.9), L"1:05");
    CHECK_EQ(media::clock(3723), L"1:02:03");
    CHECK_EQ(media::clock(-4), L"0:00");
    CHECK_EQ(media::clock(std::nan("")), L"0:00");
    CHECK_EQ(media::clock(1e12), L"0:00");
}

EVE_TEST(media_registered_for_every_family) {
    HandlerRegistry registry;
    for (const auto* ext : {".mp3", ".flac", ".ogg", ".opus", ".wav", ".m4a", ".aac", ".mkv", ".webm", ".mp4", ".avi", ".mov", ".wmv",
                            ".mid", ".ape", ".flv", ".aiff", ".mpg"}) {
        const auto* handler = registry.lookup(ext);
        CHECK(handler);
        CHECK_EQ(std::string(handler->name()), "MediaHandler");
    }
    // A file that is not what its extension says is left to the next handler or to nobody.
    CHECK(!registry.open(".mp3", take(IByteStream::fromMemory(bytes("not an mp3, just a sentence of text")))));
}

// ---- the handler -------------------------------------------------------------------------------------------------------
EVE_TEST(media_properties_and_copied_text) {
    const auto file = mp4File("isom", 10.0, {{.video = true, .width = 640, .height = 360, .timescale = 24000, .duration = 240000,
                                              .samples = 240}},
                              cat(mp4Text("\xA9nam", "Short Film"), mp4Text("\xA9" "ART", "Director")));
    auto doc = openEnglish(".mp4", file);
    const auto p = take(doc.handler->read_properties(doc));
    CHECK_EQ(p.width, 640u);
    CHECK_EQ(p.height, 360u);
    CHECK_EQ(p.comment, L"Short Film — Director");
    CHECK_EQ(detail(p, L"Duration"), L"0:10");
    CHECK_EQ(detail(p, L"Format"), L"MP4");
    CHECK_EQ(detail(p, L"Resolution"), L"640 × 360");
    CHECK_EQ(detail(p, L"Video codec"), L"H.264");
    const auto text = take(doc.handler->extract_text(doc));
    CHECK(text.starts_with(L"Short Film — Director"));
    CHECK(text.contains(L"Duration: 0:10"));

    auto audio = openEnglish(".flac", flacFile(44100, 2, 16, 44100 * 200, {{"TITLE", "Song"}}));
    const auto q = take(audio.handler->read_properties(audio));
    CHECK_EQ(q.channels, 2u);
    CHECK_EQ(q.comment, L"Song");
    CHECK_EQ(detail(q, L"Duration"), L"3:20");
    CHECK_EQ(detail(q, L"Audio codec"), L"FLAC, Stereo, 44.1 kHz, 16-bit");

    // The page of a sound draws its tags beside the cover, but the property list and the copied text carry all of them.
    auto tagged = openEnglish(".mp3", taggedMp3(false));
    const auto t = take(tagged.handler->read_properties(tagged));
    CHECK_EQ(detail(t, L"Title"), L"Night Drive");
    CHECK_EQ(detail(t, L"Artist"), L"The Testers");
    CHECK_EQ(detail(t, L"Album"), L"Fixtures");
    CHECK_EQ(detail(t, L"Year"), L"1999");
    CHECK_EQ(detail(t, L"Genre"), L"Rock");
    const auto copied = take(tagged.handler->extract_text(tagged));
    CHECK(copied.contains(L"Album: Fixtures"));
    CHECK(copied.contains(L"Genre: Rock"));
}

EVE_TEST(media_french_labels) {
    auto doc = openFrench(".flac", flacFile(44100, 2, 16, 44100 * 200, {{"TITLE", "Chanson"}}));
    const auto p = take(doc.handler->read_properties(doc));
    CHECK(detail(p, L"Durée") == L"3:20");
    CHECK(detail(p, L"Duration") == L"<missing>");
    auto plain = openFrench(".wav", wavFile());
    CHECK_EQ(take(plain.handler->read_properties(plain)).comment, L"Fichier audio");
}

EVE_TEST(media_thumbnail_is_the_cover) {
    auto doc = openEnglish(".mp3", taggedMp3(true));
    const auto image = take(doc.handler->render_thumbnail(doc, 200));
    validate(image, 200);
    const auto centre = pixel(image, image.width / 2, image.height / 2);
    const auto close = [](BYTE actual, UINT expected) { return std::abs(int(actual) - int(expected & 255)) <= 2; };
    CHECK(close(centre[0], crimson) && close(centre[1], crimson >> 8) && close(centre[2], crimson >> 16));
    CHECK_EQ(centre[3], BYTE{255});
}

EVE_TEST(media_thumbnail_without_cover_is_a_type_icon) {
    for (const auto& [ext, file] : {std::pair<std::string, Buffer>{".mp3", taggedMp3(false)}, {".wav", wavFile()},
                                    {".flac", flacFile(44100, 2, 16, 44100)}, {".ogg", opusFile(1, 2, {})}}) {
        auto doc = open(ext, file);
        const auto image = take(doc.handler->render_thumbnail(doc, 128));
        validate(image, 128);
        CHECK(colors(image) > 2);
    }
}

EVE_TEST(media_audio_page_layout) {
    auto doc = openEnglish(".mp3", taggedMp3(true));
    doc.view = {.width = 720, .height = 420, .dpi = 96};
    const auto page = take(doc.handler->render_preview_page(doc, 400, 0));
    validate(page.bitmap, 720);
    CHECK_EQ(page.bitmap.width, 720u);
    CHECK_EQ(page.bitmap.height, 420u);
    CHECK(IsRectEmpty(&page.video));   // audio has no picture area
    CHECK_EQ(page.total, size_t{0});
    // The controls exist only when Windows can decode the file; when they do, they are inside the page and do not overlap.
    if (page.controls.empty()) {
        CHECK(!doc.media.playable);
    } else {
        CHECK(doc.media.playable);
        CHECK(hasControl(page, ControlKind::play));
        CHECK(hasControl(page, ControlKind::seek));
        CHECK(hasControl(page, ControlKind::mute));
        for (const auto& c : page.controls) {
            CHECK(c.area.left >= 0 && c.area.top >= 0 && c.area.right <= 720 && c.area.bottom <= 420);
            CHECK(c.area.right > c.area.left && c.area.bottom > c.area.top);
        }
    }
    // A narrow pane drops the volume slider but keeps the essentials.
    doc.view = {.width = 360, .height = 300, .dpi = 96};
    const auto narrow = take(doc.handler->render_preview_page(doc, 400, 0));
    CHECK_EQ(narrow.bitmap.width, 360u);
    CHECK(!hasControl(narrow, ControlKind::volume));
    // Every DPI scales the bar with the page.
    doc.view = {.width = 1080, .height = 630, .dpi = 144};
    validate(take(doc.handler->render_preview_page(doc, 400, 0)).bitmap, 1080);
}

EVE_TEST(media_video_page_has_a_picture_area) {
    const auto file = mp4File("isom", 5.0, {{.video = true, .width = 640, .height = 360, .timescale = 1000, .duration = 5000,
                                             .samples = 125}});
    auto doc = openEnglish(".mp4", file);
    doc.view = {.width = 800, .height = 520, .dpi = 96};
    const auto page = take(doc.handler->render_preview_page(doc, 400, 0));
    CHECK_EQ(page.bitmap.width, 800u);
    CHECK_EQ(page.bitmap.height, 520u);
    // Whatever Windows can decode, a video gets its picture area, between the header and the transport bar.
    CHECK(!IsRectEmpty(&page.video));
    CHECK(page.video.left == 0 && page.video.right == 800);
    CHECK(page.video.top > 0 && page.video.bottom < 520);
    if (doc.media.playable) {
        CHECK(hasControl(page, ControlKind::play));
    } else {
        CHECK(page.controls.empty());
    }
    // The thumbnail of a video with nothing to show is a type icon, and it still draws.
    validate(take(doc.handler->render_thumbnail(doc, 128)), 128);
}

EVE_TEST(media_pages_follow_the_player_state) {
    auto doc = openEnglish(".wav", wavFile({.rate = 22050, .channels = 1, .seconds = 3.0}));
    doc.view = {.width = 720, .height = 420, .dpi = 96};
    const auto idle = take(doc.handler->render_preview_page(doc, 400, 0));
    doc.media.mode = PlayerMode::playing;
    doc.media.position = 1.5;
    doc.media.duration = 3.0;
    const auto playing = take(doc.handler->render_preview_page(doc, 400, 0));
    // The play button becomes a pause button and the slider knob moves: the pictures differ.
    CHECK(std::memcmp(idle.bitmap.bits, playing.bitmap.bits, size_t(720) * 420 * 4) != 0);
    doc.media.mode = PlayerMode::failed;
    const auto failed = take(doc.handler->render_preview_page(doc, 400, 0));
    CHECK(std::memcmp(playing.bitmap.bits, failed.bitmap.bits, size_t(720) * 420 * 4) != 0);
}

// ---- hostile files -----------------------------------------------------------------------------------------------------
EVE_TEST(media_truncated_and_bent_files_fail_cleanly) {
    const std::pair<std::string, Buffer> samples[]{
        {".wav", wavFile({.rate = 8000, .channels = 1, .seconds = 0.1})}, {".mp3", taggedMp3(true)},
        {".flac", flacFile(44100, 2, 16, 44100, {{"TITLE", "x"}}, solidPng(16, 16, crimson))},
        {".mp4", mp4File("isom", 3, {{}, {.video = false, .format = "mp4a"}})}, {".mkv", matroskaFile("matroska", 3, {{}})},
        {".avi", aviFile(64, 48, 10, 40000, "MJPG", true)}, {".opus", opusFile(1, 2, {{"TITLE", "t"}})},
        {".ogv", theoraVideoFile(320, 240, 25, 100, 44100, 44100, {{"TITLE", "t"}})},
        {".mid", midiFile(96, {{0, midiTempo(500000)}, {96, midiEnd()}})}, {".amr", amrFile(20)}, {".aac", adtsFrames(20)},
        {".ac3", ac3File(400)}, {".wv", wavpackFile(44100, false, 44100)}, {".tta", ttaFile(44100, 2, 16, 44100)}};
    for (const auto& [ext, file] : samples) {
        for (size_t cut : {size_t{0}, size_t{3}, size_t{11}, file.size() / 2, file.size() - 1}) {
            const Buffer part(file.begin(), file.begin() + static_cast<ptrdiff_t>(cut));
            auto stream = IByteStream::fromMemory(part);
            if (!stream) continue;
            (void)media::readFacts(**stream, ext);   // an error or partial facts; never a crash
        }
    }
    // Boxes and elements that claim more than the file holds, or nest without end.
    Buffer nested;
    for (int i = 0; i < 2000; ++i) nested = box("udta", nested);
    Buffer brand;
    addText(brand, "isom");
    addBE(brand, 0, 4);
    const auto deepMp4 = cat(box("ftyp", brand), box("moov", nested));
    (void)media::readFacts(*take(IByteStream::fromMemory(deepMp4)), ".mp4");
    Buffer huge;
    addBE(huge, 0xFFFFFFF0u, 4);
    addText(huge, "ftyp");
    addText(huge, "isom");
    addZeros(huge, 60);
    (void)media::readFacts(*take(IByteStream::fromMemory(huge)), ".mp4");
    Buffer tag;
    for (int i = 0; i < 3000; ++i) tag = ebml(0x67C8, tag);
    const auto deepTags = cat(ebml(0x1A45DFA3, {}), ebml(0x18538067, ebml(0x1254C367, ebml(0x7373, tag))));
    (void)media::readFacts(*take(IByteStream::fromMemory(deepTags)), ".mkv");
}

// A Windows N edition has no Media Foundation: every file is still described, but nothing can be played.
EVE_TEST(media_without_media_foundation_describes_the_file_only) {
    const WithoutMediaFoundation missing;
    CHECK(!media::available());
    auto audio = openEnglish(".mp3", taggedMp3(true));
    audio.view = {.width = 720, .height = 420, .dpi = 96};
    const auto audioPage = take(audio.handler->render_preview_page(audio, 400, 0));
    validate(audioPage.bitmap, 720);
    CHECK(audioPage.controls.empty() && !audio.media.playable);
    CHECK(take(audio.handler->read_properties(audio)).comment == L"Night Drive \u2014 The Testers");

    auto video = openEnglish(".mp4", mp4File("isom", 5.0, {{.video = true, .width = 640, .height = 360, .timescale = 1000,
                                                            .duration = 5000, .samples = 125}}));
    video.view = {.width = 800, .height = 520, .dpi = 96};
    const auto videoPage = take(video.handler->render_preview_page(video, 400, 0));
    validate(videoPage.bitmap, 800);
    CHECK(videoPage.controls.empty() && !video.media.playable);
    validate(take(video.handler->render_thumbnail(video, 128)), 128);

    auto french = openFrench(".mp3", taggedMp3(false));
    french.view = {.width = 720, .height = 420, .dpi = 96};
    CHECK(take(french.handler->render_preview_page(french, 400, 0)).controls.empty());
}

// Windows decides at the press of Play whether it can decode a sound: the page never waits for Media Foundation, which
// can stall for seconds on a damaged tag. A byte of the tag that the parser tolerates but Media Foundation does not is
// the case that was measured (a text encoding of 0x17 in an ID3 frame).
EVE_TEST(media_audio_page_does_not_wait_for_windows) {
    auto file = taggedMp3(true);
    file[42] = std::byte{0x17};
    auto doc = openEnglish(".mp3", file);
    doc.view = {.width = 720, .height = 420, .dpi = 96};
    const auto start = std::chrono::steady_clock::now();
    const auto page = take(doc.handler->render_preview_page(doc, 400, 0));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
    validate(page.bitmap, 720);
    if (media::available()) {
        CHECK(doc.media.playable);
        CHECK(hasControl(page, ControlKind::play));
    }
}

EVE_TEST(media_fuzz_parsers_and_handler) {
    const WithoutMediaFoundation isolated;   // the parsers are under test here, not what Windows makes of damaged files
    const auto mp4 = mp4File("isom", 10.0, {{.width = 640, .height = 360, .timescale = 24000, .duration = 240000, .samples = 240},
                                            {.video = false, .format = "mp4a"}},
                             cat(mp4Text("\xA9nam", "T"), mp4Cover(solidPng(24, 24, crimson))));
    fuzz(".mp4", mp4, 24);
    fuzz(".mkv", matroskaFile("matroska", 9, {{}, {.video = false, .codec = "A_AAC"}}, "Title"), 24);
    fuzz(".avi", aviFile(64, 48, 10, 40000, "MJPG", true, {{"INAM", "t"}}), 24);
    fuzz(".mp3", taggedMp3(true), 24);
    fuzz(".flac", flacFile(44100, 2, 16, 44100, {{"TITLE", "x"}}, solidPng(16, 16, crimson)), 24);
    fuzz(".opus", opusFile(2, 2, {{"TITLE", "t"}}), 24);
    fuzz(".wav", wavFile({.rate = 8000, .channels = 1, .seconds = 0.2}, {{"INAM", "t"}}), 24);
    fuzz(".ogv", theoraVideoFile(320, 240, 25, 100, 44100, 44100 * 4, {{"TITLE", "t"}}), 24);
    fuzz(".mid", midiFile(96, {{0, midiTempo(500000)}, {96, Buffer{std::byte{0x90}, std::byte{60}, std::byte{90}}}, {96, midiEnd()}}), 24);
    fuzz(".amr", amrFile(20), 24);
    fuzz(".aac", adtsFrames(20), 24);
    fuzz(".ac3", ac3File(400), 24);
    fuzz(".wv", wavpackFile(44100, false, 44100), 24);
    fuzz(".tta", ttaFile(44100, 2, 16, 44100), 24);
}
}
