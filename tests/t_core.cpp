#include "harness.h"

using namespace eve;
namespace {
Bytes bytes(std::string_view s) { return std::as_bytes(std::span(s)); }
template<class T> T take(Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(*result);
}
Document open(std::string ext, Bytes b) {
    return take(HandlerRegistry{}.open(ext, take(IByteStream::fromMemory(b))));
}
Properties check(std::string ext, Bytes b) {
    std::cout << "Testing " << ext << std::endl;
    auto d = open(ext, b);
    auto properties = take(d.handler->read_properties(d));
    for (bool preview : {false, true}) {
        auto image = take(preview ? d.handler->render_preview(d, 96) : d.handler->render_thumbnail(d, 96));
        CHECK(image.width && image.height && image.width <= 96 && image.height <= 96);
        bool visible = false;
        for (size_t i = 0; i < image.width * image.height; ++i) {
            const auto* p = image.bits + 4 * i;
            CHECK(p[0] <= p[3] && p[1] <= p[3] && p[2] <= p[3]);
            visible |= p[3] != 0;
        }
        CHECK(visible);
    }
    return properties;
}
void put(Buffer& b, size_t at, uint32_t value, size_t n = 4) {
    for (size_t i = 0; i < n; ++i) b.at(at + i) = static_cast<std::byte>((value >> (8*i)) & 255);
}
Buffer exif() {
    wil::com_ptr<IStream> stream;
    THROW_IF_FAILED(CreateStreamOnHGlobal(nullptr, TRUE, stream.put()));
    wil::com_ptr<IWICBitmapEncoder> encoder;
    THROW_IF_FAILED(imaging()->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, encoder.put()));
    THROW_IF_FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));
    wil::com_ptr<IWICBitmapFrameEncode> frame;
    THROW_IF_FAILED(encoder->CreateNewFrame(frame.put(), nullptr));
    THROW_IF_FAILED(frame->Initialize(nullptr));
    THROW_IF_FAILED(frame->SetSize(32, 16));
    auto format = GUID_WICPixelFormat24bppBGR;
    THROW_IF_FAILED(frame->SetPixelFormat(&format));
    std::array<BYTE,32*16*3> pixels{};
    pixels.fill(90);
    THROW_IF_FAILED(frame->WritePixels(16, 32*3, static_cast<UINT>(pixels.size()), pixels.data()));
    THROW_IF_FAILED(frame->Commit());
    THROW_IF_FAILED(encoder->Commit());
    auto input = take(IByteStream::fromCom(stream.get()));
    auto jpeg = take(input->read(0, input->size()));
    Buffer b(44);
    memcpy(b.data(), "II*\0", 4);
    put(b, 4, 8);
    put(b, 10, 14);
    put(b, 14, 2, 2);
    put(b, 16, 513, 2); put(b, 18, 4, 2); put(b, 20, 1); put(b, 24, 44);
    put(b, 28, 514, 2); put(b, 30, 4, 2); put(b, 32, 1); put(b, 36, static_cast<UINT>(jpeg.size()));
    b.insert(b.end(), jpeg.begin(), jpeg.end());
    return b;
}
Buffer packModel() {
    const auto xml = R"(<model><resources><object id="1"><mesh><vertices>
        <vertex x="0" y="0" z="0"/><vertex x="1" y="0" z="0"/><vertex x="0" y="1" z="0"/>
        </vertices><triangles><triangle v1="0" v2="1" v3="2"/></triangles></mesh></object></resources>
        <build><item objectid="1"/></build></model>)"sv;
    mz_zip_archive zip{};
    CHECK(mz_zip_writer_init_heap(&zip, 0, 0));
    auto close = wil::scope_exit([&] { mz_zip_writer_end(&zip); });
    CHECK(mz_zip_writer_add_mem(&zip, "3D/3dmodel.model", xml.data(), xml.size(), 6));
    void* p{};
    size_t n{};
    CHECK(mz_zip_writer_finalize_heap_archive(&zip, &p, &n));
    auto freeZip = wil::scope_exit([&] { mz_free(p); });
    auto start = static_cast<std::byte*>(p);
    return {start, start + n};
}
Buffer packZip(std::initializer_list<std::pair<const char*, std::string_view>> entries) {
    mz_zip_archive zip{};
    CHECK(mz_zip_writer_init_heap(&zip, 0, 0));
    auto close = wil::scope_exit([&] { mz_zip_writer_end(&zip); });
    for (const auto& [name, data] : entries)
        CHECK(mz_zip_writer_add_mem(&zip, name, data.data(), data.size(), data.empty() ? 0 : 6));
    void* p{};
    size_t n{};
    CHECK(mz_zip_writer_finalize_heap_archive(&zip, &p, &n));
    auto freeZip = wil::scope_exit([&] { mz_free(p); });
    auto start = static_cast<std::byte*>(p);
    return {start, start + n};
}
// Colour class of `token` (first occurrence) in the last of `lines`, which are lexed in order with the grammar of `ext`.
syntax::Kind kindOf(std::string_view ext, std::initializer_list<std::wstring_view> lines, std::wstring_view token) {
    syntax::Lexer lexer(syntax::grammarFor(ext));
    std::vector<syntax::Span> spans;
    std::wstring_view last;
    for (const auto line : lines) {
        spans.clear();
        lexer.line(line, spans);
        last = line;
    }
    const auto at = last.find(token);
    CHECK(at != std::wstring_view::npos);
    for (const auto& span : spans)
        if (span.start <= at && at < span.start + span.length) return span.kind;
    return syntax::Kind::plain;
}
Buffer gzip(std::string_view s) {
    Buffer b(10);
    memcpy(b.data(), "\x1f\x8b\x08", 3);
    size_t n{};
    void* p = tdefl_compress_mem_to_heap(s.data(), s.size(), &n, 0);
    CHECK(p);
    auto freeData = wil::scope_exit([&] { mz_free(p); });
    b.resize(n + 18);
    memcpy(b.data() + 10, p, n);
    put(b, n + 10, static_cast<UINT>(mz_crc32(0, reinterpret_cast<const BYTE*>(s.data()), s.size())));
    put(b, n + 14, static_cast<UINT>(s.size()));
    return b;
}
EVE_TEST(core_legacy) {
    HandlerRegistry registry;
    auto stream = take(IByteStream::fromMemory(bytes("{\"test\":true}")));
    // Windows-native formats stay blocked; archives are supported now, so their extensions only reject wrong content.
    for (auto ext : {".gif",".png",".jpg",".pdf",".JpG",".TTF"}) CHECK(!registry.open(ext, stream));
    // RTF, plain text and INI files are drawn in the preview pane only. JSON is no RTF, but it is text.
    CHECK(registry.lookup(".rtf") && HandlerRegistry::previewOnly(".rtf") && !HandlerRegistry::blocked(".rtf"));
    CHECK(!registry.open(".rtf", stream));
    for (auto ext : {".txt",".ini"}) {
        CHECK(registry.lookup(ext) && HandlerRegistry::previewOnly(ext) && !HandlerRegistry::blocked(ext));
        CHECK(registry.open(ext, stream));
    }
    for (auto ext : {".zip",".rar",".7z",".tar",".gz",".bz2"}) {
        CHECK(registry.lookup(ext) && HandlerRegistry::previewOnly(ext) && !HandlerRegistry::blocked(ext));
        CHECK(!registry.open(ext, stream));
    }
    for (auto ext : HandlerRegistry::kWindowsNativeBlocklist) CHECK(!registry.lookup(ext));
    for (auto h : HandlerRegistry::handlers()) for (auto ext : h->extensions()) CHECK(registry.lookup(ext) == h);
    CHECK(!stream->read(1, maxInput + 1));
    CHECK(!stream->read(UINT64_MAX, 1));
    CHECK(!registry.open(".qoi", stream));
    CHECK(!registry.open(".unknown", stream));
    const auto svg = R"(<svg xmlns="http://www.w3.org/2000/svg" width="32" height="16">
        <rect width="32" height="16" fill="#ff0000"/></svg>)"sv;
    CHECK(check(".svg", bytes(svg)).height == 16);
    CHECK(check(".svg", bytes(R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 10 20">
        <circle cx="5" cy="5" r="3"/></svg>)")).height == 20);
    auto compressed = gzip(svg);
    CHECK(check(".svgz", compressed).width == 32);
    compressed.back() ^= std::byte{1};
    auto bad = open(".svgz", compressed);
    CHECK(!bad.handler->read_properties(bad));
    auto qoi = bytes("qoif\0\0\0\2\0\0\0\1\4\0\xff\xff\0\0\x80\xc0\0\0\0\0\0\0\0\1"sv);
    CHECK(check(".QOI", qoi).channels == 4);
    auto d = open(".qoi", qoi);
    auto bitmap = take(d.handler->render_thumbnail(d, 32));
    CHECK(bitmap.bits[2] == 128 && bitmap.bits[3] == 128 && bitmap.bits[6] == 128);
    auto truncated = open(".qoi", qoi.first(15));
    CHECK(!truncated.handler->render_thumbnail(truncated, 32));
    CHECK(check(".ppm", bytes("P6\n2 1\n255\n\xff\0\0\0\xff\0"sv)).width == 2);
    CHECK(check(".pgm", bytes("P2\n2 1\n255\n0 255\n")).channels == 1);
    CHECK(check(".pbm", bytes("P4\n2 1\n\x80"sv)).width == 2);
    Buffer tga(21);
    put(tga, 2, 2, 1); put(tga, 12, 1, 2); put(tga, 14, 1, 2); put(tga, 16, 24, 1);
    CHECK(check(".tga", tga).width == 1);
    CHECK(check(".hdr", bytes("#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 1\n\x80\x40\x20\x80"sv)).height == 1);
    Buffer pic(111);
    memcpy(pic.data(), "\x53\x80\xf6\x34", 4);
    memcpy(pic.data() + 88, "PICT\0\1\0\1", 8);
    memcpy(pic.data() + 104, "\0\x08\0\xe0", 4);
    CHECK(check(".pic", pic).channels == 3);
    Buffer photoshop(47);
    memcpy(photoshop.data(), "8BPS\0\2", 6);
    memcpy(photoshop.data() + 12, "\0\3\0\0\0\1\0\0\0\1\0\10\0\3", 14);
    CHECK(check(".psb", photoshop).channels == 3);
    photoshop[5] = std::byte{1};
    photoshop.resize(43);
    CHECK(check(".psd", photoshop).channels == 3);
    CHECK(check(".stl", bytes("solid a\nfacet normal 0 0 1\nouter loop\nvertex 0 0 0\nvertex 1 0 0\n"
        "vertex 0 1 0\nendloop\nendfacet\nendsolid a\n")).triangles == 1);
    Buffer stl(134);
    put(stl, 80, 1);
    const float points[]{0,0,0, 1,0,0, 0,1,0};
    memcpy(stl.data() + 96, points, sizeof(points));
    CHECK(check(".stl", stl).vertices == 3);
    CHECK(check(".obj", bytes("v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nf -4 -3 -2 -1\n")).triangles == 2);
    CHECK(check(".off", bytes("OFF\n3 1 0\n0 0 0\n1 0 0\n0 1 0\n3 0 1 2")).vertices == 3);
    CHECK(check(".ply", bytes("ply\nformat ascii 1.0\nelement vertex 3\nelement face 1\nend_header\n"
        "0 0 0\n1 0 0\n0 1 0\n3 0 1 2")).triangles == 1);
    CHECK(check(".3mf", packModel()).triangles == 1);
    const std::string blob(1536, 'a');
    auto zip = packZip({{"docs/readme.txt", "hello"}, {"src/core/a.cpp", "int a;\n"},
                        {"src/b.h", "#pragma once\n"}, {"src/data.bin", blob}, {"empty/", ""}});
    auto listing = check(".jar", zip);
    CHECK(listing.files == 4 && listing.folders == 4 && listing.bytes == 5 + 7 + 13 + 1536);
    auto jar = open(".jar", zip);
    jar.language = take(Language::parse("en"));
    CHECK(take(jar.handler->read_properties(jar)).comment == L"4 files | 4 folders | 1.5 KiB");
    jar.language = Language{MAKELANGID(LANG_FRENCH, SUBLANG_FRENCH_CANADIAN)};
    CHECK(take(jar.handler->read_properties(jar)).comment == L"4 fichiers | 4 dossiers | 1,5 Kio");
    CHECK(check(".apk", packZip({{"AndroidManifest.xml", "<m/>"}})).files == 1);
    CHECK(check(".vsix", packZip({{"empty/", ""}})).folders == 1);
    // Backslashes split folders; invalid UTF-8 falls back to CP437; controls are neutralised.
    auto odd = check(".whl", packZip({{"win\\dir\\f.txt", "x"}, {"\x01\x02.txt", "y"}, {"caf\xe9.txt", "z"}}));
    CHECK(odd.files == 3 && odd.folders == 2);
    CHECK(check(".nupkg", packZip({})).files == 0);
    auto halfZip = open(".jar", Bytes(zip).first(zip.size() / 2));
    CHECK(!halfZip.handler->read_properties(halfZip));
    CHECK(!halfZip.handler->render_preview(halfZip, 96));
    auto forged = zip;
    put(forged, forged.size() - 22 + 12, 0x7fffffff);
    auto huge = open(".jar", forged);
    CHECK(!huge.handler->read_properties(huge));
    Buffer junk(200, std::byte{0x41});
    memcpy(junk.data(), "PK\x03\x04", 4);
    auto garbage = open(".xpi", junk);
    CHECK(!garbage.handler->render_thumbnail(garbage, 96));
    // .zip is no longer native-blocked: a real archive opens and a non-archive is refused on content.
    CHECK(registry.open(".zip", take(IByteStream::fromMemory(zip))));
    CHECK(!registry.open(".zip", take(IByteStream::fromMemory(bytes("not a zip")))));
    CHECK(!registry.open(".jar", take(IByteStream::fromMemory(bytes("not a zip")))));
    CHECK(check(".json", bytes("{\"key\": 42}\n")).lines == 1);
    CHECK(check(".webmanifest", bytes(R"({"name":"App","icons":[{"src":"a.png","sizes":"192x192"}]})")).lines == 1);
    using syntax::Kind;
    CHECK(syntax::highlighted(".webmanifest") && syntax::highlighted(".py") && !syntax::highlighted(".ff"));
    constexpr auto manifest = LR"({"name": "Demo", "size": 42, "standalone": true})"sv;
    CHECK(kindOf(".webmanifest", {manifest}, L"\"name\"") == Kind::property);
    CHECK(kindOf(".webmanifest", {manifest}, L"\"Demo\"") == Kind::string);
    CHECK(kindOf(".webmanifest", {manifest}, L"42") == Kind::number);
    CHECK(kindOf(".webmanifest", {manifest}, L"true") == Kind::keyword);
    CHECK(kindOf(".py", {L"def load(path):  # read"}, L"def") == Kind::keyword);
    CHECK(kindOf(".py", {L"def load(path):  # read"}, L"# read") == Kind::comment);
    CHECK(kindOf(".py", {L"text = \"\"\"doc", L"still a string"}, L"still") == Kind::string);
    CHECK(kindOf(".c", {L"/* start", L"still a comment */ int a;"}, L"still") == Kind::comment);
    CHECK(kindOf(".c", {L"/* start", L"still a comment */ int a;"}, L"int") != Kind::comment);
    CHECK(kindOf(".md", {L"# Title"}, L"Title") == Kind::heading);
    CHECK(kindOf(".md", {L"```python", L"def f(): pass"}, L"def") == Kind::keyword);
    CHECK(kindOf(".md", {L"```python", L"def f(): pass", L"```", L"def plain"}, L"def") == Kind::plain);
    CHECK(kindOf(".diff", {L"+added line"}, L"added") == Kind::added);
    CHECK(kindOf(".diff", {L"-removed line"}, L"removed") == Kind::removed);
    CHECK(kindOf(".css", {L"a { color: red; }"}, L"color") == Kind::property);
    CHECK(kindOf(".unknown", {L"def keyword"}, L"def") == Kind::plain);
    CHECK(check(".pnm", bytes("P6\n2 1\n255\n\xff\0\0\0\xff\0"sv)).width == 2);
    CHECK(check(".ff", bytes("farbfeld\0\0\0\2\0\0\0\1\xff\xff\0\0\0\0\xff\xff\0\0\xff\xff\0\0\xff\xff"sv)).width == 2);
    const auto ico = icoFile(L"TEST", 0x3366cc);
    CHECK(ico.size() > 22 && ico[2] == std::byte{1} && ico[4] == std::byte{7});
    CHECK(check(".ico", ico).width == 256);
    auto iconDoc = open(".ico", ico);
    iconDoc.language = take(Language::parse("en"));
    CHECK(take(iconDoc.handler->read_properties(iconDoc)).comment ==
        L"7 images: 256 x 256, 128 x 128, 64 x 64, 48 x 48, 32 x 32, 24 x 24, 16 x 16");
    auto cutIcon = open(".ico", Bytes(ico).first(100));
    CHECK(!cutIcon.handler->render_thumbnail(cutIcon, 64));
    // Only .ico left the native blocklist; its neighbours stay rejected.
    CHECK(registry.lookup(".ico") && !registry.lookup(".png") && !registry.lookup(".gif"));
    const auto pageIcon = typeIcon(L"SVG", 0xf0821e, 64);
    CHECK(pageIcon.width == 64 && pageIcon.bits[3] == 0 && pageIcon.bits[4 * (32 * 64 + 32) + 3] == 255);
    constexpr auto red = R"(<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">
        <rect width="64" height="64" fill="#ff0000"/></svg>)"sv;
    auto vector = open(".svg", bytes(red));
    const auto stamped = take(vector.handler->render_thumbnail(vector, 96));
    const auto isRed = [&](const Bitmap& b, UINT x, UINT y) {
        const auto* p = b.bits + 4 * (size_t(y) * b.width + x);
        return p[2] == 255 && p[1] == 0 && p[0] == 0;
    };
    CHECK(isRed(stamped, 5, 5) && !isRed(stamped, 84, 84));
    const auto tiny = take(vector.handler->render_thumbnail(vector, 32));
    CHECK(isRed(tiny, 26, 26));
    auto heic = registry.open(".heic", take(IByteStream::fromMemory(bytes("not an image"))));
    CHECK(!heic || !heic->handler->render_thumbnail(*heic, 32));
    CHECK(check(".csv", bytes("a,b\n\"c,d\",e\n")).columns == 2);
    auto csv = open(".csv", bytes("\"a,b,c,d\";b;c\n1;2;3\n"));
    csv.language = Language{MAKELANGID(LANG_FRENCH, SUBLANG_FRENCH_CANADIAN)};
    auto french = take(csv.handler->read_properties(csv));
    CHECK(french.columns == 3 && french.comment == L"2 lignes | 3 colonnes | UTF-8");
    csv.language = Language{MAKELANGID(LANG_GERMAN, SUBLANG_GERMAN)};
    CHECK(take(csv.handler->read_properties(csv)).comment == L"2 lines | 3 columns | UTF-8");
    auto single = open(".py", bytes("text"));
    single.language = take(Language::parse("en"));
    CHECK(take(single.handler->read_properties(single)).comment == L"1 line | UTF-8");
    CHECK(take(Language::parse("auto")).id == GetUserDefaultUILanguage());
    CHECK(!Language::parse("unknown"));
    CHECK(check(".py", bytes("# Markdown\r\ntext")).encoding == L"UTF-8");
    CHECK(check(".tsv", bytes("\xff\xfe" "a\0\t\0b\0"sv)).encoding == L"UTF-16LE");
    auto raw = exif();
    CHECK(check(".nef", raw).width == 32);
    auto rawDoc = open(".nef", raw);
    using namespace std::chrono;
    std::array<double, 21> times{};
    for (auto& ms : times) {
        const auto start = steady_clock::now();
        auto image = take(rawDoc.handler->render_thumbnail(rawDoc, 128));
        ms = duration<double, std::milli>(steady_clock::now() - start).count();
        CHECK(image.height == 16);
    }
    std::ranges::sort(times);
    std::cout << "EXIF WIC 32x16 warm median: " << times[10] << " ms; target < 3 ms\n";
    CHECK(times[10] < 3.0);
}
}
