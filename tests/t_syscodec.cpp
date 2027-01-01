#include "t_raw_fixtures.h"
#include "raw_dds.h"

// System-codec tests. Files are built in memory, and whatever needs a codec asks WIC first: this machine's codecs
// decide at run time what can be decoded, so every assertion that depends on one is skipped when it is missing.
namespace {
using namespace rawfx;

void expect(bool ok, const std::string& what) {
    if (!ok) throw std::runtime_error(what);
}
template<class F> std::chrono::milliseconds timed(F&& work) {
    const auto start = std::chrono::steady_clock::now();
    work();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
}
const IFormatHandler& codec(std::string_view ext) {
    const auto* handler = HandlerRegistry{}.lookup(ext);
    if (!handler) throw std::runtime_error(std::string(ext) + " is not registered");
    return *handler;
}
Buffer octets(std::initializer_list<unsigned> values) {
    Buffer out;
    for (const auto v : values) out.push_back(static_cast<std::byte>(v));
    return out;
}
template<class T> std::string refusal(const Result<T>& result) { return result ? std::string() : result.error().message; }
bool cleanRefusal(const std::string& message) {
    return message == "No WIC codec is installed for this format" || message == "Invalid or unsupported image";
}

// ---- Signatures ---------------------------------------------------------------------------------------------------
Buffer ftyp(std::string_view major, std::string_view compatible = {}) {
    Buffer b;
    pushNumber(b, 16 + compatible.size(), 4, false);
    pushBytes(b, bytes("ftyp"));
    pushBytes(b, bytes(major));
    pushNumber(b, 0, 4, false);
    pushBytes(b, bytes(compatible));
    return b;
}
Buffer jp2Signature() { return buffer("\0\0\0\x0cjP  \r\n\x87\n"sv); }
Buffer jxlContainer() { return buffer("\0\0\0\x0cJXL \r\n\x87\n"sv); }
Buffer j2kStream() { return octets({0xFF, 0x4F, 0xFF, 0x51, 0x00, 0x2F}); }
Buffer jxlStream() { return octets({0xFF, 0x0A, 0x00, 0x00}); }

// ---- DDS files ----------------------------------------------------------------------------------------------------
struct Dds {
    UINT width = 64, height = 32, mips = 1, depth = 0;
    std::string code = "DXT1";                    // FourCC; empty when the masks describe the layout
    uint32_t pixelFlags = 0, bits = 0, red = 0, green = 0, blue = 0, alpha = 0;
    uint32_t caps2 = 0;
    std::optional<uint32_t> codeValue;            // a FourCC given as a number (Direct3D 9 format ids)
    std::optional<uint32_t> dxgi;                 // adds the DX10 extension with this format
    uint32_t dimension = 3, misc = 0, array = 1;
};
Buffer ddsFile(const Dds& d, const Buffer& payload = {}) {
    Buffer file(d.dxgi ? 148 : 128);
    put(file, 0, 0x20534444);   // "DDS "
    put(file, 4, 124);
    put(file, 8, 0x1007 | (d.mips > 1 ? 0x20000 : 0) | (d.depth ? 0x800000 : 0));
    put(file, 12, d.height);
    put(file, 16, d.width);
    put(file, 24, d.depth);
    put(file, 28, d.mips);
    put(file, 76, 32);
    if (d.codeValue) {
        put(file, 80, 0x4);
        put(file, 84, *d.codeValue);
    } else if (const std::string code = d.dxgi ? "DX10" : d.code; !code.empty()) {
        put(file, 80, 0x4);
        for (size_t i = 0; i < 4 && i < code.size(); ++i) put(file, 84 + i, static_cast<unsigned char>(code[i]), 1);
    } else {
        put(file, 80, d.pixelFlags);
    }
    put(file, 88, d.bits);
    put(file, 92, d.red);
    put(file, 96, d.green);
    put(file, 100, d.blue);
    put(file, 104, d.alpha);
    put(file, 108, 0x1000 | (d.mips > 1 ? 0x400008 : 0));
    put(file, 112, d.caps2);
    if (d.dxgi) {
        put(file, 128, *d.dxgi);
        put(file, 132, d.dimension);
        put(file, 136, d.misc);
        put(file, 140, d.array);
    }
    pushBytes(file, payload);
    return file;
}
dds::Header parsed(const Buffer& file) {
    const auto header = dds::parse(file);
    if (!header) throw std::runtime_error("the header was refused");
    return *header;
}

// Solid 4 x 4 blocks in BC1 (8 bytes) or BC3 (16 bytes): the left and the right half of each mip level have their own
// colour, and every level has other colours so that the level a thumbnail was taken from can be told.
constexpr uint32_t red565 = 0xF800, green565 = 0x07E0, blue565 = 0x001F, yellow565 = 0xFFE0, gray565 = 0x8410;
uint32_t ladder(UINT level, UINT width, UINT x) {
    if (level == 0) return x < width / 2 ? red565 : blue565;
    if (level == 1) return x < width / 2 ? green565 : yellow565;
    return gray565;
}
Buffer blockLevels(UINT width, UINT height, UINT levels, size_t blockBytes = 8) {
    Buffer out;
    for (UINT level = 0; level < levels; ++level) {
        const UINT w = std::max(1u, width >> level), h = std::max(1u, height >> level);
        for (UINT y = 0; y < (h + 3) / 4; ++y)
            for (UINT x = 0; x < (w + 3) / 4; ++x) {
                if (blockBytes == 16) pushBytes(out, octets({0xFF, 0xFF, 0, 0, 0, 0, 0, 0}));   // opaque alpha block
                const auto color = ladder(level, w, x * 4);
                pushNumber(out, color, 2, true);
                pushNumber(out, color, 2, true);
                pushNumber(out, 0, 4, true);
            }
    }
    return out;
}
using Rgb = std::array<int, 3>;
constexpr Rgb redRgb{255, 0, 0}, greenRgb{0, 255, 0}, blueRgb{0, 0, 255}, yellowRgb{255, 255, 0}, grayRgb{132, 130, 132};
bool isColor(const Bitmap& image, UINT x, UINT y, const Rgb& want, int tolerance) {
    const auto p = pixel(image, x, y);
    return std::abs(p[2] - want[0]) <= tolerance && std::abs(p[1] - want[1]) <= tolerance && std::abs(p[0] - want[2]) <= tolerance;
}
// Centres of the left and right halves.
bool halves(const Bitmap& image, const Rgb& left, const Rgb& right, int tolerance = 16) {
    return image.width >= 2 && isColor(image, image.width / 4, image.height / 2, left, tolerance) &&
           isColor(image, 3 * image.width / 4, image.height / 2, right, tolerance);
}

// How many frames (mip levels) the installed decoder finds in `file`; 0 when it cannot open it.
UINT frames(const Buffer& file) try {
    const auto stream = take(IByteStream::fromMemory(file));
    const auto input = stream->rewind();
    wil::com_ptr<IWICBitmapDecoder> decoder;
    UINT count{};
    if (FAILED(imaging()->CreateDecoderFromStream(input.get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.put())) ||
        FAILED(decoder->GetFrameCount(&count)))
        return 0;
    return count;
} catch (...) {
    return 0;
}
bool decodable(const Buffer& file, UINT least = 1) {
    if (frames(file) >= least) return true;
    std::cout << "  skipped: this machine's codec cannot decode the sample\n";
    return false;
}

// ---- HEIC, when this machine can make one ---------------------------------------------------------------------------
std::optional<Buffer> heifFile(UINT w, UINT h) try {
    wil::com_ptr<IStream> stream;
    THROW_IF_FAILED(CreateStreamOnHGlobal(nullptr, TRUE, stream.put()));
    wil::com_ptr<IWICBitmapEncoder> encoder;
    THROW_IF_FAILED(imaging()->CreateEncoder(GUID_ContainerFormatHeif, nullptr, encoder.put()));
    THROW_IF_FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));
    wil::com_ptr<IWICBitmapFrameEncode> frame;
    THROW_IF_FAILED(encoder->CreateNewFrame(frame.put(), nullptr));
    THROW_IF_FAILED(frame->Initialize(nullptr));
    THROW_IF_FAILED(frame->SetSize(w, h));
    auto format = GUID_WICPixelFormat32bppBGR;
    THROW_IF_FAILED(frame->SetPixelFormat(&format));
    if (!IsEqualGUID(format, GUID_WICPixelFormat32bppBGR)) return std::nullopt;
    std::vector<BYTE> pixels(size_t(w) * h * 4, 255);
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) {
            BYTE* p = &pixels[(size_t(y) * w + x) * 4];
            const auto& c = x < w / 2 ? redRgb : blueRgb;
            p[0] = static_cast<BYTE>(c[2]);
            p[1] = static_cast<BYTE>(c[1]);
            p[2] = static_cast<BYTE>(c[0]);
        }
    THROW_IF_FAILED(frame->WritePixels(h, w * 4, static_cast<UINT>(pixels.size()), pixels.data()));
    THROW_IF_FAILED(frame->Commit());
    THROW_IF_FAILED(encoder->Commit());
    auto input = take(IByteStream::fromCom(stream.get()));
    return take(input->read(0, input->size()));
} catch (...) {
    return std::nullopt;
}
const std::optional<Buffer>& heicSample() {
    static const auto sample = heifFile(64, 32);
    return sample;
}

// A file that reports `size` bytes but only owns its first bytes, so that the size limits can be tried without memory.
class SparseStream final : public IByteStream {
    uint64_t size_;
    Buffer head_;
public:
    SparseStream(uint64_t size, Buffer head) : size_(size), head_(std::move(head)) {}
    uint64_t size() const override { return size_; }
    Result<Buffer> read(uint64_t offset, size_t length) const override {
        if (offset > size_) return fail("Offset beyond the end of the stream");
        Buffer out(static_cast<size_t>(std::min<uint64_t>(length, size_ - offset)));
        for (size_t i = 0; i < out.size() && offset + i < head_.size(); ++i) out[i] = head_[static_cast<size_t>(offset + i)];
        return out;
    }
    wil::com_ptr<IStream> rewind() const override { return {}; }
};
Document openSparse(std::string ext, uint64_t size, Buffer head) {
    auto doc = take(HandlerRegistry{}.open(std::move(ext), std::make_shared<SparseStream>(size, std::move(head))));
    doc.language = take(Language::parse("en"));
    return doc;
}

// ---- The handler -----------------------------------------------------------------------------------------------------
EVE_TEST(syscodec_handler_covers_the_system_codec_extensions) {
    if (!needs(".dds")) return;
    std::vector<std::string_view> wanted{".avif", ".dds", ".heic", ".heif", ".hif", ".j2k", ".jp2", ".jpf", ".jpx", ".jxl"};
    std::vector<std::string_view> have(std::begin(groups::systemCodec), std::end(groups::systemCodec));
    std::ranges::sort(have);
    CHECK(have == wanted);
    for (const auto ext : wanted) {
        const auto& handler = codec(ext);
        expect(handler.name() == "SystemCodecHandler", std::string(ext) + " belongs to another handler");
        expect(handler.range_read(), std::string(ext) + " should be read by ranges");
    }
}

EVE_TEST(syscodec_probe_accepts_the_signature_of_each_format) {
    if (!needs(".dds")) return;
    const auto accepts = [](std::string_view ext, const Buffer& head, std::string_view what) {
        expect(codec(ext).probe(ext, head), std::string(ext) + " should accept " + std::string(what));
    };
    for (const auto ext : {".heic", ".heif", ".hif"})
        for (const auto brand : {"heic", "heix", "hevc", "hevx", "heim", "heis", "mif1", "msf1"}) {
            accepts(ext, ftyp(brand), brand);
            accepts(ext, ftyp(brand, "mif1heic"), brand);
        }
    for (const auto brand : {"avif", "avis", "mif1", "msf1"}) accepts(".avif", ftyp(brand, "miaf"), brand);
    accepts(".j2k", j2kStream(), "a codestream");
    for (const auto ext : {".jp2", ".jpx", ".jpf"}) accepts(ext, join({jp2Signature(), ftyp("jp2 ")}), "the JP2 signature box");
    accepts(".jxl", jxlStream(), "a bare codestream");
    accepts(".jxl", jxlContainer(), "the container signature");
    accepts(".dds", buffer("DDS "sv), "the magic");
}

EVE_TEST(syscodec_probe_rejects_other_content) {
    if (!needs(".dds")) return;
    const auto rejects = [](std::string_view ext, const Buffer& head, std::string_view what) {
        expect(!codec(ext).probe(ext, head), std::string(ext) + " should refuse " + std::string(what));
    };
    const Buffer png = octets({0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 13});
    const Buffer jpeg = octets({0xFF, 0xD8, 0xFF, 0xE0, 0, 16, 'J', 'F', 'I', 'F', 0, 1});
    const Buffer text = buffer("just some text that is long enough"sv);
    for (const auto ext : {".heic", ".heif", ".hif"}) {
        rejects(ext, ftyp("avif"), "an AVIF brand");
        rejects(ext, ftyp("isom"), "a generic MP4 brand");
        rejects(ext, ftyp("jp2 "), "a JPEG 2000 brand");
        rejects(ext, join({octets({0, 0, 0, 24}), buffer("ftxp"sv), buffer("heic"sv)}), "a misspelt box type");
        rejects(ext, buffer("xxxxftyp"sv), "a header without a brand");
    }
    rejects(".avif", ftyp("heic"), "a HEIC brand");
    rejects(".avif", ftyp("isom"), "a generic MP4 brand");
    rejects(".j2k", jp2Signature(), "the JP2 box signature");
    rejects(".j2k", octets({0xFF, 0x4F, 0xFF, 0x52, 0, 0}), "a wrong second marker");
    for (const auto ext : {".jp2", ".jpx", ".jpf"}) {
        rejects(ext, j2kStream(), "a bare codestream");
        rejects(ext, buffer("\0\0\0\x0dhP  \r\n\x87\n"sv), "a damaged signature box");
        rejects(ext, ftyp("jp2 "), "an ISO box without the signature box");
    }
    rejects(".jxl", jpeg, "a JPEG");
    rejects(".jxl", j2kStream(), "a JPEG 2000 codestream");
    rejects(".jxl", octets({0xFF, 0x0B, 0, 0}), "a wrong second byte");
    rejects(".dds", buffer("DDS\0"sv), "a magic without its space");
    rejects(".dds", buffer("dds "sv), "a lower case magic");
    for (const auto ext : groups::systemCodec) {
        rejects(ext, png, "a PNG");
        rejects(ext, text, "text");
        rejects(ext, Buffer(64, std::byte{0}), "zeros");
        rejects(ext, {}, "nothing");
        rejects(ext, octets({'D'}), "a single byte");
        rejects(ext, Buffer(11, std::byte{'f'}), "a short file");
    }
}

// ---- The DDS header reader -------------------------------------------------------------------------------------------
EVE_TEST(syscodec_dds_parser_reads_sizes_and_mip_levels) {
    const auto plain = parsed(ddsFile({.width = 256, .height = 64}));
    CHECK(plain.width == 256 && plain.height == 64);
    CHECK(plain.depth == 1 && plain.mips == 1 && plain.arraySize == 1 && plain.kind == dds::Kind::texture);
    CHECK(plain.format == "DXT1");
    const auto mipped = parsed(ddsFile({.width = 256, .height = 64, .mips = 9, .code = "DXT5"}));
    CHECK(mipped.mips == 9 && mipped.format == "DXT5");
    const auto odd = parsed(ddsFile({.width = 65536, .height = 1}));
    CHECK(odd.width == 65536 && odd.height == 1);
}

EVE_TEST(syscodec_dds_parser_clamps_the_mip_count_to_what_the_size_allows) {
    CHECK(parsed(ddsFile({.width = 64, .height = 32, .mips = 99})).mips == 7);      // 64, 32, 16, 8, 4, 2, 1
    CHECK(parsed(ddsFile({.width = 1, .height = 1, .mips = 9})).mips == 1);
    CHECK(parsed(ddsFile({.width = 65536, .height = 1, .mips = 99})).mips == 17);
    auto zero = ddsFile({.width = 64, .height = 32, .mips = 2});
    put(zero, 28, 0);
    CHECK(parsed(zero).mips == 1);
    auto unflagged = ddsFile({.width = 64, .height = 32});   // the count is only honoured when the header says it is there
    put(unflagged, 28, 5);
    CHECK(parsed(unflagged).mips == 1);
}

EVE_TEST(syscodec_dds_parser_names_the_four_cc_formats) {
    for (const auto code : {"DXT1", "DXT2", "DXT3", "DXT4", "DXT5", "ATI1", "ATI2", "BC4U", "BC5S", "RGBG", "GRGB", "UYVY", "YUY2"})
        expect(parsed(ddsFile({.code = code})).format == code, code);
    CHECK(parsed(ddsFile({.code = "ABC "})).format == "ABC");   // padding is not part of the name
    const std::pair<uint32_t, const char*> numbers[]{{36, "A16B16G16R16"}, {111, "R16F"}, {112, "G16R16F"},
                                                     {113, "A16B16G16R16F"}, {114, "R32F"}, {115, "G32R32F"},
                                                     {116, "A32B32G32R32F"}};
    for (const auto& [id, name] : numbers) expect(parsed(ddsFile({.codeValue = id})).format == name, name);
    CHECK(parsed(ddsFile({.codeValue = 0x00000001})).format == "0x00000001");   // not printable: shown as a number
    CHECK(parsed(ddsFile({.codeValue = 0x80414243})).format == "0x80414243");
}

EVE_TEST(syscodec_dds_parser_describes_uncompressed_layouts) {
    struct Layout { const char* name; uint32_t flags, bits, red, green, blue, alpha; };
    const Layout layouts[]{
        {"A8R8G8B8", 0x41, 32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000},
        {"X8R8G8B8", 0x40, 32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0},
        {"A8B8G8R8", 0x41, 32, 0x000000FF, 0x0000FF00, 0x00FF0000, 0xFF000000},
        {"R8G8B8", 0x40, 24, 0xFF0000, 0x00FF00, 0x0000FF, 0},
        {"R5G6B5", 0x40, 16, 0xF800, 0x07E0, 0x001F, 0},
        {"A1R5G5B5", 0x41, 16, 0x7C00, 0x03E0, 0x001F, 0x8000},
        {"A4R4G4B4", 0x41, 16, 0x0F00, 0x00F0, 0x000F, 0xF000},
        {"G16R16", 0x40, 32, 0x0000FFFF, 0xFFFF0000, 0, 0},
        {"L8", 0x20000, 8, 0xFF, 0, 0, 0},
        {"A8L8", 0x20001, 16, 0x00FF, 0, 0, 0xFF00},
        {"A8", 0x2, 8, 0, 0, 0, 0xFF},
        {"YUV 16-bit", 0x200, 16, 0, 0, 0, 0},
    };
    for (const auto& l : layouts) {
        const Dds d{.code = "", .pixelFlags = l.flags, .bits = l.bits, .red = l.red, .green = l.green, .blue = l.blue, .alpha = l.alpha};
        expect(parsed(ddsFile(d)).format == l.name, l.name);
    }
    CHECK(parsed(ddsFile({.code = "", .pixelFlags = 0x40, .bits = 0})).format.empty());   // no bit count: unknown
    CHECK(parsed(ddsFile({.code = "", .pixelFlags = 0})).format.empty());                  // no known pixel format flag
}

EVE_TEST(syscodec_dds_parser_reads_the_dx10_extension) {
    const std::pair<uint32_t, const char*> names[]{{2, "R32G32B32A32_FLOAT"}, {28, "R8G8B8A8_UNORM"}, {71, "BC1_UNORM"},
                                                   {77, "BC3_UNORM"}, {80, "BC4_UNORM"}, {83, "BC5_UNORM"},
                                                   {95, "BC6H_UF16"}, {98, "BC7_UNORM"}, {99, "BC7_UNORM_SRGB"},
                                                   {115, "B4G4R4A4_UNORM"}, {116, "DXGI 116"}, {0xFFFFFFFF, "DXGI 4294967295"}};
    for (const auto& [id, name] : names) expect(parsed(ddsFile({.dxgi = id})).format == name, name);
    CHECK(parsed(ddsFile({.dxgi = 98, .array = 6})).arraySize == 6);
    CHECK(parsed(ddsFile({.dxgi = 98, .array = 0})).arraySize == 1);
    CHECK(parsed(ddsFile({.dxgi = 98, .array = 70000})).arraySize == 1);   // absurd counts are ignored
    CHECK(parsed(ddsFile({.dxgi = 98, .misc = 4})).kind == dds::Kind::cubemap);
    CHECK(parsed(ddsFile({.dxgi = 98, .dimension = 4})).kind == dds::Kind::volume);
    CHECK(parsed(ddsFile({.dxgi = 98})).kind == dds::Kind::texture);
}

EVE_TEST(syscodec_dds_parser_tells_cubemaps_and_volumes_apart) {
    CHECK(parsed(ddsFile({.caps2 = 0x200 | 0xFC00})).kind == dds::Kind::cubemap);
    const auto volume = parsed(ddsFile({.width = 32, .height = 16, .depth = 8, .caps2 = 0x200000}));
    CHECK(volume.kind == dds::Kind::volume && volume.depth == 8);
    CHECK(parsed(ddsFile({.width = 32, .height = 16, .mips = 99, .depth = 8, .caps2 = 0x200000})).mips == 6);   // depth counts too
    CHECK(parsed(ddsFile({.depth = 8, .caps2 = 0x200 | 0x200000})).kind == dds::Kind::volume);   // the volume flag wins
    CHECK(parsed(ddsFile({.depth = 8})).depth == 1);                                             // a plain texture has no depth
    auto unflagged = ddsFile({.depth = 8, .caps2 = 0x200000});
    put(unflagged, 8, 0x1007);   // the depth flag is missing, so the field is not trusted
    CHECK(parsed(unflagged).depth == 1);
    CHECK(parsed(ddsFile({.depth = 70000, .caps2 = 0x200000})).depth == 1);
}

EVE_TEST(syscodec_dds_parser_refuses_damaged_headers) {
    const auto good = ddsFile({.width = 64, .height = 32});
    CHECK(dds::parse(good).has_value());
    const auto damaged = [&](size_t at, uint64_t value, size_t n = 4) {
        auto file = good;
        put(file, at, value, n);
        return dds::parse(file).has_value();
    };
    CHECK(!damaged(0, 'X', 1));            // magic
    CHECK(!damaged(3, 0, 1));              // magic without its space
    CHECK(!damaged(4, 123) && !damaged(4, 125) && !damaged(4, 0));   // header size
    CHECK(!damaged(76, 31) && !damaged(76, 33) && !damaged(76, 0));  // pixel format size
    CHECK(!damaged(12, 0) && !damaged(16, 0));                       // zero height, zero width
    CHECK(!damaged(12, 65537) && !damaged(16, 65537));               // beyond the largest texture
    CHECK(!damaged(12, 0xFFFFFFFF) && !damaged(16, 0x80000000));
    CHECK(dds::parse(Bytes(good).first(127)) == std::nullopt);       // one byte short of the header
    CHECK(dds::parse(Bytes{}) == std::nullopt);
    const auto extended = ddsFile({.dxgi = 98});
    CHECK(dds::parse(extended).has_value());
    CHECK(dds::parse(Bytes(extended).first(147)) == std::nullopt);   // DX10 needs its 20 bytes too
    CHECK(dds::parse(Bytes(extended).first(128)) == std::nullopt);
    CHECK(dds::parse(Bytes(good).first(128)).has_value());           // nothing beyond the header is read
}

// ---- DDS properties and cards ----------------------------------------------------------------------------------------
EVE_TEST(syscodec_dds_properties_come_from_the_header) {
    if (!needs(".dds")) return;
    const auto p = props(openEnglish(".dds", ddsFile({.width = 256, .height = 128, .mips = 9, .code = "DXT5"})));
    CHECK(p.width == 256 && p.height == 128);
    CHECK(p.comment == L"256 x 128 | DXT5");
    CHECK(detail(p, L"Image size") == L"256 x 128");
    CHECK(detail(p, L"Format") == L"DXT5");
    CHECK(detail(p, L"Mip levels") == L"9");
    CHECK(detail(p, L"Type") == L"2D texture");
    CHECK(detail(p, L"Array size").empty());   // only arrays have one
}

EVE_TEST(syscodec_dds_properties_name_cubemaps_volumes_and_arrays) {
    if (!needs(".dds")) return;
    const auto cube = props(openEnglish(".dds", ddsFile({.width = 32, .height = 32, .mips = 6, .caps2 = 0xFE00})));
    CHECK(detail(cube, L"Type") == L"Cubemap" && detail(cube, L"Mip levels") == L"6");
    const auto volume = props(openEnglish(".dds", ddsFile({.width = 32, .height = 16, .depth = 8, .caps2 = 0x200000})));
    CHECK(detail(volume, L"Type") == L"Volume texture" && detail(volume, L"Image size") == L"32 x 16 x 8");
    CHECK(volume.width == 32 && volume.height == 16);
    const auto array = props(openEnglish(".dds", ddsFile({.width = 64, .height = 64, .mips = 7, .dxgi = 98, .array = 6})));
    CHECK(detail(array, L"Array size") == L"6" && detail(array, L"Format") == L"BC7_UNORM");
    CHECK(array.comment == L"64 x 64 | BC7_UNORM");
    const auto unknown = props(openEnglish(".dds", ddsFile({.code = "", .pixelFlags = 0})));
    CHECK(unknown.comment == L"64 x 32" && detail(unknown, L"Format").empty());   // the format row is left out, not guessed
}

EVE_TEST(syscodec_dds_details_are_translated) {
    if (!needs(".dds")) return;
    const auto fr = take(Language::parse("fr"));
    CHECK(fr.text(L"Mip levels") != L"Mip levels" && fr.text(L"Image size") != L"Image size");
    const auto cube = props(openFrench(".dds", ddsFile({.width = 32, .height = 32, .mips = 6, .dxgi = 98, .misc = 4, .array = 6})));
    CHECK(detail(cube, fr.text(L"Image size")) == L"32 x 32");
    CHECK(detail(cube, fr.text(L"Mip levels")) == L"6");
    CHECK(detail(cube, fr.text(L"Array size")) == L"6");
    CHECK(detail(cube, fr.text(L"Type")) == L"Texture cubique");
    const auto volume = props(openFrench(".dds", ddsFile({.depth = 4, .caps2 = 0x200000})));
    CHECK(detail(volume, fr.text(L"Type")) == L"Texture volumique");
    const auto flat = props(openFrench(".dds", ddsFile({})));
    CHECK(detail(flat, fr.text(L"Type")) == L"Texture 2D");
    CHECK(fr.text(L"No preview for this DDS pixel format") != L"No preview for this DDS pixel format");
}

EVE_TEST(syscodec_dds_formats_the_codec_cannot_decode_get_a_card) {
    if (!needs(".dds")) return;
    const std::vector<Buffer> samples{
        ddsFile({.width = 64, .height = 64, .mips = 7, .dxgi = 98}),                                      // BC7
        ddsFile({.width = 64, .height = 64, .mips = 7, .dxgi = 95}),                                      // BC6H
        ddsFile({.width = 64, .height = 64, .dxgi = 28, .array = 4}),                                     // RGBA array
        ddsFile({.width = 32, .height = 32, .mips = 6, .caps2 = 0xFE00}),                                 // cubemap
        ddsFile({.width = 32, .height = 32, .depth = 8, .caps2 = 0x200000}),                              // volume
        ddsFile({.width = 64, .height = 32, .code = "", .pixelFlags = 0x41, .bits = 32, .red = 0xFF0000,
                 .green = 0xFF00, .blue = 0xFF, .alpha = 0xFF000000}),                                    // A8R8G8B8
        ddsFile({.width = 64, .height = 32, .code = "ATI2"}),
    };
    for (const auto& file : samples) {
        const auto doc = openEnglish(".dds", file);
        const auto thumbnail = thumb(doc, 96);
        validate(thumbnail, 96);
        const auto preview = take(doc.handler->render_preview(doc, 256));
        validate(preview, 256);
        if (frames(file) == 0) CHECK(colors(preview) > 8);   // the card has text and a picture, not a flat colour
    }
}

EVE_TEST(syscodec_dds_cards_come_in_every_language) {
    if (!needs(".dds")) return;
    const auto file = ddsFile({.width = 64, .height = 64, .mips = 7, .dxgi = 98, .misc = 4, .array = 6});
    for (const auto* language : {"en", "fr"}) {
        auto doc = open(".dds", file);
        doc.language = take(Language::parse(language));
        validate(take(doc.handler->render_preview(doc, 300)), 300);
        validate(take(doc.handler->render_thumbnail(doc, 64)), 64);
    }
}

EVE_TEST(syscodec_dds_with_a_broken_header_fails_without_a_card) {
    if (!needs(".dds")) return;
    const auto junk = join({buffer("DDS "sv), Buffer(124, std::byte{0x5A})});
    const auto doc = openEnglish(".dds", junk);
    const auto thumbnail = doc.handler->render_thumbnail(doc, 64);
    const auto preview = doc.handler->render_preview(doc, 128);
    const auto properties = doc.handler->read_properties(doc);
    CHECK(!thumbnail && !preview && !properties);
    CHECK(cleanRefusal(refusal(thumbnail)) && cleanRefusal(refusal(preview)) && cleanRefusal(refusal(properties)));
    const auto cut = openEnglish(".dds", Buffer(junk.begin(), junk.begin() + 64));   // even shorter than the header
    CHECK(!cut.handler->render_thumbnail(cut, 64) && !cut.handler->read_properties(cut));
}

// ---- Textures the installed DDS decoder understands ------------------------------------------------------------------
EVE_TEST(syscodec_dds_thumbnails_use_the_smallest_mip_level_that_is_big_enough) {
    if (!needs(".dds")) return;
    const auto file = ddsFile({.width = 64, .height = 32, .mips = 7}, blockLevels(64, 32, 7));
    if (!decodable(file, 7)) return;
    const auto doc = openEnglish(".dds", file);
    struct Want { UINT side, width; Rgb left, right; };
    const Want wanted[]{{128, 64, redRgb, blueRgb},     // never enlarged: the whole texture
                        {64, 64, redRgb, blueRgb},
                        {48, 48, redRgb, blueRgb},      // level 0, scaled down
                        {32, 32, greenRgb, yellowRgb},  // level 1 is exactly big enough
                        {20, 20, greenRgb, yellowRgb},
                        {16, 16, grayRgb, grayRgb},
                        {8, 8, grayRgb, grayRgb},
                        {4, 4, grayRgb, grayRgb}};
    for (const auto& want : wanted) {
        const auto image = thumb(doc, want.side);
        const auto what = std::format("side {}: {} x {}", want.side, image.width, image.height);
        expect(image.width == want.width && image.height == want.width / 2, what);
        expect(halves(image, want.left, want.right), what + " has the wrong level");
    }
    const auto preview = take(doc.handler->render_preview(doc, 64));   // a preview of a texture is the picture as well
    CHECK(preview.width == 64 && halves(preview, redRgb, blueRgb));
    const auto p = props(doc);
    CHECK(p.width == 64 && p.height == 32 && detail(p, L"Mip levels") == L"7");
}

EVE_TEST(syscodec_dds_dxt5_and_dx10_bc1_textures_decode) {
    if (!needs(".dds")) return;
    const auto dxt5 = ddsFile({.width = 32, .height = 16, .code = "DXT5"}, blockLevels(32, 16, 1, 16));
    if (decodable(dxt5)) {
        const auto image = thumb(openEnglish(".dds", dxt5), 64);
        CHECK(image.width == 32 && image.height == 16 && halves(image, redRgb, blueRgb));
    }
    const auto dx10 = ddsFile({.width = 32, .height = 16, .dxgi = 71}, blockLevels(32, 16, 1));
    if (decodable(dx10)) {
        const auto doc = openEnglish(".dds", dx10);
        const auto image = thumb(doc, 64);
        CHECK(image.width == 32 && image.height == 16 && halves(image, redRgb, blueRgb));
        CHECK(detail(props(doc), L"Format") == L"BC1_UNORM");
    }
}

EVE_TEST(syscodec_dds_tolerates_missing_and_extra_payload) {
    if (!needs(".dds")) return;
    const auto header = ddsFile({.width = 64, .height = 32, .mips = 7});   // no pixel data at all
    const auto truncated = ddsFile({.width = 64, .height = 32, .mips = 7}, Buffer(200, std::byte{0}));
    auto trailing = ddsFile({.width = 64, .height = 32, .mips = 7}, blockLevels(64, 32, 7));
    pushBytes(trailing, Buffer(4096, std::byte{0xAB}));
    const Buffer* const files[]{&header, &truncated, &trailing};
    for (const auto* file : files) {
        const auto doc = openEnglish(".dds", *file);
        const auto start = std::chrono::steady_clock::now();
        if (const auto image = doc.handler->render_thumbnail(doc, 64)) validate(*image, 64);
        if (const auto image = doc.handler->render_preview(doc, 128)) validate(*image, 128);
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
        CHECK(props(doc).width == 64);
    }
}

// ---- Sizes and limits ------------------------------------------------------------------------------------------------
EVE_TEST(syscodec_dds_absurd_sizes_stay_bounded) {
    if (!needs(".dds")) return;
    const auto crumbs = blockLevels(8, 8, 1);   // a few blocks: far less than the header promises
    const std::pair<UINT, UINT> sizes[]{{4096, 4096}, {4097, 4096}, {8192, 8192}, {16384, 16384}, {65536, 65536}, {65536, 1}, {1, 65536}};
    for (const auto& [w, h] : sizes) {
        const auto doc = openEnglish(".dds", ddsFile({.width = w, .height = h}, crumbs));
        const auto what = std::format("{} x {}", w, h);
        std::chrono::milliseconds thumbnailTime{}, previewTime{};
        thumbnailTime = timed([&] { if (const auto image = doc.handler->render_thumbnail(doc, 96)) validate(*image, 96); });
        previewTime = timed([&] { if (const auto image = doc.handler->render_preview(doc, 256)) validate(*image, 256); });
        expect(thumbnailTime < std::chrono::seconds(3) && previewTime < std::chrono::seconds(3), what + " took too long");
        const auto p = props(doc);   // the header tells the size whatever the decoder does
        expect(p.width == w && p.height == h, what + " has the wrong size");
    }
}

EVE_TEST(syscodec_huge_files_are_not_read) {
    if (!needs(".dds")) return;
    // A 2 GiB texture is over the 1 GiB limit of DDS files: it is described from its header and shown as a card.
    const auto texture = ddsFile({.width = 4096, .height = 4096, .mips = 13});
    const auto big = openSparse(".dds", 2ull << 30, texture);
    const auto p = props(big);
    CHECK(p.width == 4096 && p.height == 4096 && detail(p, L"Mip levels") == L"13");
    validate(thumb(big, 96), 96);
    validate(take(big.handler->render_preview(big, 256)), 256);
    // Other formats stop at 32 MiB and have no header to fall back on.
    const std::pair<const char*, Buffer> limited[]{{".heic", ftyp("heic")},
                                                   {".jp2", join({jp2Signature(), ftyp("jp2 ")})},
                                                   {".jxl", jxlStream()},
                                                   {".avif", ftyp("avif")},
                                                   {".j2k", j2kStream()}};
    for (const auto& [ext, head] : limited) {
        const auto doc = openSparse(ext, 64 * MiB, head);
        const auto thumbnail = doc.handler->render_thumbnail(doc, 64);
        const auto properties = doc.handler->read_properties(doc);
        expect(refusal(thumbnail) == "Format size limit exceeded", std::string(ext) + " thumbnail: " + refusal(thumbnail));
        expect(refusal(properties) == "Format size limit exceeded", std::string(ext) + " properties: " + refusal(properties));
    }
}

// ---- Other containers ------------------------------------------------------------------------------------------------
EVE_TEST(syscodec_broken_files_fail_cleanly) {
    if (!needs(".dds")) return;
    const Buffer junk(300, std::byte{0x5A});
    const std::pair<const char*, Buffer> samples[]{
        {".heic", join({ftyp("heic", "mif1"), junk})},          {".heif", join({ftyp("mif1", "heic"), junk})},
        {".hif", join({ftyp("heix"), junk})},                   {".avif", join({ftyp("avif", "mif1"), junk})},
        {".jp2", join({jp2Signature(), junk})},                 {".jpx", join({jp2Signature(), ftyp("jpx "), junk})},
        {".jpf", join({jp2Signature(), junk})},                 {".j2k", join({j2kStream(), junk})},
        {".jxl", join({jxlStream(), junk})},                    {".jxl", join({jxlContainer(), junk})},
        {".heic", ftyp("heic")},                                {".jp2", jp2Signature()},
    };
    for (const auto& [ext, file] : samples) {
        const auto doc = openEnglish(ext, file);
        std::chrono::milliseconds spent = timed([&] {
            const auto thumbnail = doc.handler->render_thumbnail(doc, 64);
            const auto preview = doc.handler->render_preview(doc, 128);
            const auto properties = doc.handler->read_properties(doc);
            for (const auto& message : {refusal(thumbnail), refusal(preview), refusal(properties)})
                expect(cleanRefusal(message), std::string(ext) + ": \"" + message + "\"");
        });
        expect(spent < std::chrono::seconds(5), std::string(ext) + " took too long");
    }
}

EVE_TEST(syscodec_heic_files_decode_through_the_installed_codec) {
    if (!needs(".heic")) return;
    const auto& file = heicSample();
    if (!file) {
        std::cout << "  skipped: this machine has no HEIF encoder to make a sample\n";
        return;
    }
    expect(codec(".heic").probe(".heic", *file), "the encoder's brand is not accepted");
    for (const auto ext : {".heic", ".heif", ".hif"}) {
        const auto doc = openEnglish(ext, *file);
        const auto image = doc.handler->render_thumbnail(doc, 64);
        if (!image) {
            expect(cleanRefusal(image.error().message), std::string(ext) + ": " + image.error().message);
            std::cout << "  skipped: no HEIF decoder for " << ext << "\n";
            continue;
        }
        expect(image->width == 64 && image->height == 32, std::string(ext) + " has the wrong size");
        expect(halves(*image, redRgb, blueRgb), std::string(ext) + " has the wrong colours");
        const auto p = props(doc);
        CHECK(p.width == 64 && p.height == 32 && p.comment == L"64 x 32");
        const auto shrunk = thumb(doc, 16);   // scaled down, not cropped
        CHECK(shrunk.width == 16 && shrunk.height == 8 && halves(shrunk, redRgb, blueRgb));
        validate(take(doc.handler->render_preview(doc, 128)), 128);
    }
    CHECK(!codec(".avif").probe(".avif", *file));   // the wrong brand for an AVIF file
}

// ---- Robustness ------------------------------------------------------------------------------------------------------
EVE_TEST(syscodec_fuzz_textures) {
    if (!needs(".dds")) return;
    fuzz(".dds", ddsFile({.width = 64, .height = 32, .mips = 7}, blockLevels(64, 32, 7)));
    fuzz(".dds", ddsFile({.width = 32, .height = 16, .code = "DXT5"}, blockLevels(32, 16, 1, 16)));
    fuzz(".dds", ddsFile({.width = 64, .height = 64, .mips = 7, .dxgi = 98, .array = 3}), 64);
    fuzz(".dds", ddsFile({.width = 32, .height = 32, .mips = 6, .caps2 = 0xFE00}), 64, 11);
    fuzz(".dds", ddsFile({.width = 32, .height = 16, .depth = 8, .caps2 = 0x200000}), 64, 13);
    fuzz(".dds", ddsFile({.width = 64, .height = 32, .code = "", .pixelFlags = 0x41, .bits = 32, .red = 0xFF0000,
                          .green = 0xFF00, .blue = 0xFF, .alpha = 0xFF000000}), 64, 17);
}

EVE_TEST(syscodec_fuzz_containers) {
    if (!needs(".dds")) return;
    const Buffer junk(400, std::byte{0x33});
    fuzz(".heic", join({ftyp("heic", "mif1"), junk}));
    fuzz(".avif", join({ftyp("avif", "mif1"), junk}));
    fuzz(".jp2", join({jp2Signature(), ftyp("jp2 "), junk}));
    fuzz(".j2k", join({j2kStream(), junk}));
    fuzz(".jxl", join({jxlStream(), junk}));
    fuzz(".jxl", join({jxlContainer(), junk}));
    if (const auto& file = heicSample()) fuzz(".heic", *file, 24);
}
}
