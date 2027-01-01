#pragma once
#include "graphics.h"
#include "tools.h"
#include "syntax.h"
#include <miniz.h>
#include <chrono>
#include <iostream>
#include <random>
#include <stdexcept>

// Shared test harness. Each test file registers cases with EVE_TEST(name); tests/test_main.cpp runs them all (or only
// those whose name contains argv[1]) and reports every failure instead of stopping at the first.
//   build\x64-debug\visual_core_tests.exe            run everything
//   build\x64-debug\visual_core_tests.exe archive    run the tests whose name contains "archive"
//   build\x64-debug\visual_core_tests.exe --shard 2/4 --times    the second quarter of the tests, with timings
//   EVE_FUZZ_SEED=9 EVE_FUZZ_ROUNDS=500 build\x64-debug\visual_core_tests.exe robust    a longer, different fuzz campaign
#define CHECK(condition) do { if (!(condition)) throw std::runtime_error( \
    std::format("{}:{}: {}", __FILE__, __LINE__, #condition)); } while (false)
// CHECK_EQ(actual, expected) is CHECK(actual == expected) that reports both values when it fails.
#define CHECK_EQ(actual, expected) do { const auto& actual_ = (actual); const auto& expected_ = (expected); \
    if (!(actual_ == expected_)) throw std::runtime_error(std::format("{}:{}: {}\n    actual:   {}\n    expected: {}", \
        __FILE__, __LINE__, #actual, tests::show(actual_), tests::show(expected_))); } while (false)

namespace tests {
using Fn = void (*)();
inline std::vector<std::pair<std::string_view, Fn>>& all() {
    static std::vector<std::pair<std::string_view, Fn>> list;
    return list;
}
struct Registrar {
    Registrar(std::string_view name, Fn fn) { all().emplace_back(name, fn); }
};
// A value as one readable line: text with its control characters and non-ASCII letters escaped.
inline std::string show(std::wstring_view text) {
    std::string out = "\"";
    for (const wchar_t c : text) {
        if (c == L'\r') out += "\\r";
        else if (c == L'\n') out += "\\n";
        else if (c == L'\t') out += "\\t";
        else if (c == L'"' || c == L'\\') out += std::format("\\{}", static_cast<char>(c));
        else if (c >= 0x20 && c < 0x7f) out += static_cast<char>(c);
        else out += std::format("\\u{:04X}", static_cast<unsigned>(c));
    }
    return out + '"';
}
inline std::string show(std::string_view text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '\r') out += "\\r";
        else if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else if (c == '"' || c == '\\') out += std::format("\\{}", c);
        else if (static_cast<unsigned char>(c) >= 0x20 && static_cast<unsigned char>(c) < 0x7f) out += c;
        else out += std::format("\\x{:02X}", static_cast<unsigned char>(c));
    }
    return out + '"';
}
template<class T> requires (!std::convertible_to<const T&, std::string_view> && std::formattable<T, char>)
std::string show(const T& value) { return std::format("{}", value); }
}
#define EVE_TEST(name) static void name(); static const tests::Registrar name##_registrar{#name, name}; static void name()

namespace tests {
using namespace eve;

inline Bytes bytes(std::string_view s) { return std::as_bytes(std::span(s)); }
template<class T> T take(Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(*result);
}
inline void take(Result<void> result) {
    if (!result) throw std::runtime_error(result.error().message);
}
inline Document open(std::string ext, Bytes b) {
    return take(HandlerRegistry{}.open(ext, take(IByteStream::fromMemory(b))));
}
// Same, with English messages so tests can compare text regardless of the machine's display language.
inline Document openEnglish(std::string ext, Bytes b) {
    auto doc = open(std::move(ext), b);
    doc.language = take(Language::parse("en"));
    return doc;
}
inline Document openFrench(std::string ext, Bytes b) {
    auto doc = open(std::move(ext), b);
    doc.language = take(Language::parse("fr"));
    return doc;
}
inline std::array<BYTE, 4> pixel(const Bitmap& image, UINT x, UINT y) {   // B, G, R, A (premultiplied)
    const BYTE* p = image.bits + 4 * (size_t(y) * image.width + x);
    return {p[0], p[1], p[2], p[3]};
}
// Number of distinct colours (capped at `cap`): a blank or single-colour render has 1 or 2.
inline size_t colors(const Bitmap& image, size_t cap = 64) {
    std::vector<uint32_t> seen;
    for (size_t i = 0; i < size_t(image.width) * image.height && seen.size() < cap; ++i) {
        uint32_t v;
        std::memcpy(&v, image.bits + 4 * i, 4);
        if (std::ranges::find(seen, v) == seen.end()) seen.push_back(v);
    }
    return seen.size();
}
inline void validate(const Bitmap& image, UINT side) {
    CHECK(image.width && image.height && image.width <= side && image.height <= side);
    bool visible = false;
    for (size_t i = 0; i < size_t(image.width) * image.height; ++i) {
        const auto* p = image.bits + 4 * i;
        CHECK(p[0] <= p[3] && p[1] <= p[3] && p[2] <= p[3]);   // premultiplied alpha
        visible |= p[3] != 0;
    }
    CHECK(visible);
}
// Opens `b` as `ext`, reads its properties and renders a 96 px thumbnail and preview; returns the properties.
inline Properties check(std::string ext, Bytes b) {
    std::cout << "Testing " << ext << std::endl;
    auto d = open(ext, b);
    auto properties = take(d.handler->read_properties(d));
    for (bool preview : {false, true})
        validate(take(preview ? d.handler->render_preview(d, 96) : d.handler->render_thumbnail(d, 96)), 96);
    return properties;
}
inline void put(Buffer& b, size_t at, uint64_t value, size_t n = 4) {   // little endian
    for (size_t i = 0; i < n; ++i) b.at(at + i) = static_cast<std::byte>((value >> (8 * i)) & 255);
}
inline void putBE(Buffer& b, size_t at, uint64_t value, size_t n = 4) {
    for (size_t i = 0; i < n; ++i) b.at(at + i) = static_cast<std::byte>((value >> (8 * (n - 1 - i))) & 255);
}
inline Buffer join(std::initializer_list<Bytes> parts) {
    Buffer out;
    for (auto part : parts) out.insert(out.end(), part.begin(), part.end());
    return out;
}
inline Buffer buffer(std::string_view s) { return Buffer(bytes(s).begin(), bytes(s).end()); }

// ---- tar fixtures ---------------------------------------------------------------------------------------------
struct TarItem {
    std::string name, data;
    char type = '0';    // '5' = directory
    enum class Long { none, gnu, pax } longName = Long::gnu;   // gnu: only for names over 100 bytes; pax: always
};
inline Buffer tarBlock(std::string_view name, uint64_t size, char type) {
    Buffer h(512, std::byte{0});
    const auto set = [&](size_t at, std::string_view s) { std::memcpy(h.data() + at, s.data(), s.size()); };
    set(0, name.substr(0, 100));
    set(100, "0000644");
    set(108, "0000000");
    set(116, "0000000");
    set(124, std::format("{:011o}", size));
    set(136, "00000000000");
    set(148, "        ");
    h[156] = static_cast<std::byte>(type);
    set(257, "ustar");
    set(263, "00");
    unsigned sum = 0;
    for (auto b : h) sum += std::to_integer<unsigned>(b);
    set(148, std::format("{:06o}", sum));
    h[154] = std::byte{0};
    h[155] = std::byte{' '};
    return h;
}
inline Buffer tarArchive(std::initializer_list<TarItem> items, bool terminate = true) {
    Buffer out;
    const auto append = [&](const Buffer& block) { out.insert(out.end(), block.begin(), block.end()); };
    const auto payload = [&](std::string_view data) {
        const auto raw = bytes(data);
        out.insert(out.end(), raw.begin(), raw.end());
        out.resize((out.size() + 511) / 512 * 512);
    };
    for (const auto& item : items) {
        std::string shortName = item.name;
        if (item.longName == TarItem::Long::pax) {
            const std::string body = "path=" + item.name + "\n";
            size_t length = body.size() + 2;
            while (std::to_string(length).size() + 1 + body.size() != length)
                length = std::to_string(length).size() + 1 + body.size();
            const auto record = std::to_string(length) + ' ' + body;
            append(tarBlock("PaxHeader", record.size(), 'x'));
            payload(record);
            shortName = item.name.substr(0, 100);
        } else if (item.name.size() > 100 && item.longName == TarItem::Long::gnu) {
            append(tarBlock("././@LongLink", item.name.size() + 1, 'L'));
            payload(item.name + '\0');
            shortName = item.name.substr(0, 100);
        }
        append(tarBlock(shortName, item.type == '5' ? 0 : item.data.size(), item.type));
        if (item.type != '5') payload(item.data);
    }
    if (terminate) out.resize(out.size() + 1024);
    return out;
}

// ---- In-memory fixtures ---------------------------------------------------------------------------------------
inline Buffer packZip(std::initializer_list<std::pair<const char*, std::string_view>> entries, bool store = false) {
    mz_zip_archive zip{};
    CHECK(mz_zip_writer_init_heap(&zip, 0, 0));
    auto close = wil::scope_exit([&] { mz_zip_writer_end(&zip); });
    for (const auto& [name, data] : entries)
        CHECK(mz_zip_writer_add_mem(&zip, name, data.data(), data.size(), store || data.empty() ? 0 : 6));
    void* p{};
    size_t n{};
    CHECK(mz_zip_writer_finalize_heap_archive(&zip, &p, &n));
    auto freeZip = wil::scope_exit([&] { mz_free(p); });
    auto start = static_cast<std::byte*>(p);
    return {start, start + n};
}
// Binary entries (PNG thumbnails and the like).
inline Buffer packZipBytes(const std::vector<std::pair<std::string, Buffer>>& entries, bool store = false) {
    mz_zip_archive zip{};
    CHECK(mz_zip_writer_init_heap(&zip, 0, 0));
    auto close = wil::scope_exit([&] { mz_zip_writer_end(&zip); });
    for (const auto& [name, data] : entries)
        CHECK(mz_zip_writer_add_mem(&zip, name.c_str(), data.data(), data.size(), store || data.empty() ? 0 : 6));
    void* p{};
    size_t n{};
    CHECK(mz_zip_writer_finalize_heap_archive(&zip, &p, &n));
    auto freeZip = wil::scope_exit([&] { mz_free(p); });
    auto start = static_cast<std::byte*>(p);
    return {start, start + n};
}
inline Buffer gzip(std::string_view s) {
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
// A w x h PNG filled with 0xRRGGBB at the given alpha (straight alpha in the file).
inline Buffer solidPng(UINT w, UINT h, UINT rgb, BYTE alpha = 255) {
    auto image = dib(w, h);
    const BYTE r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255;
    for (size_t i = 0; i < size_t(w) * h; ++i) {
        image.bits[4 * i + 0] = static_cast<BYTE>(b * alpha / 255);
        image.bits[4 * i + 1] = static_cast<BYTE>(g * alpha / 255);
        image.bits[4 * i + 2] = static_cast<BYTE>(r * alpha / 255);
        image.bits[4 * i + 3] = alpha;
    }
    return pngBytes(image);
}
inline Buffer solidJpeg(UINT w, UINT h, BYTE gray = 90) {
    wil::com_ptr<IStream> stream;
    THROW_IF_FAILED(CreateStreamOnHGlobal(nullptr, TRUE, stream.put()));
    wil::com_ptr<IWICBitmapEncoder> encoder;
    THROW_IF_FAILED(imaging()->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, encoder.put()));
    THROW_IF_FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));
    wil::com_ptr<IWICBitmapFrameEncode> frame;
    THROW_IF_FAILED(encoder->CreateNewFrame(frame.put(), nullptr));
    THROW_IF_FAILED(frame->Initialize(nullptr));
    THROW_IF_FAILED(frame->SetSize(w, h));
    auto format = GUID_WICPixelFormat24bppBGR;
    THROW_IF_FAILED(frame->SetPixelFormat(&format));
    std::vector<BYTE> pixels(size_t(w) * h * 3, gray);
    THROW_IF_FAILED(frame->WritePixels(h, w * 3, static_cast<UINT>(pixels.size()), pixels.data()));
    THROW_IF_FAILED(frame->Commit());
    THROW_IF_FAILED(encoder->Commit());
    auto input = take(IByteStream::fromCom(stream.get()));
    return take(input->read(0, input->size()));
}

// ---- Robustness -----------------------------------------------------------------------------------------------
// Feeds mutated copies of `sample` (truncations, random bytes, damaged headers) through the whole handler pipeline.
// Failing is fine; crashing, hanging (> 3 s per case) or running out of memory is not. The fixed seeds make the default
// run repeatable; EVE_FUZZ_SEED=<n> shifts every seed and EVE_FUZZ_ROUNDS=<n> raises every round count, for a longer or
// different campaign. A hang names the seed and the round, so the case can be replayed with the same two variables.
inline uint32_t fuzzSetting(const wchar_t* name) {
    wchar_t text[16]{};
    const DWORD length = GetEnvironmentVariableW(name, text, ARRAYSIZE(text));
    if (!length || length >= ARRAYSIZE(text)) return 0;
    wchar_t* stop{};
    const auto value = wcstoul(text, &stop, 10);
    return *stop ? 0u : static_cast<uint32_t>(value);
}
inline void fuzz(std::string_view ext, Bytes sample, int rounds = 48, uint32_t seed = 7) {
    static const uint32_t shift = fuzzSetting(L"EVE_FUZZ_SEED");
    static const uint32_t extra = fuzzSetting(L"EVE_FUZZ_ROUNDS");
    seed += shift * 2654435761u;
    rounds = std::max(rounds, static_cast<int>(std::min<uint32_t>(extra, 1'000'000)));
    std::mt19937 rng(seed);
    for (int i = 0; i < rounds; ++i) {
        Buffer mutated(sample.begin(), sample.end());
        if (mutated.empty()) return;
        switch (i % 4) {
        case 0: mutated.resize(rng() % mutated.size() + 1); break;
        case 1: for (auto k = 1 + rng() % 8; k--;) mutated[rng() % mutated.size()] = static_cast<std::byte>(rng()); break;
        case 2: for (auto k = 1 + rng() % 6; k--;) mutated[rng() % std::min<size_t>(mutated.size(), 160)] = static_cast<std::byte>(rng()); break;
        default:
            for (auto k = 1 + rng() % 3; k--;) {
                const auto at = rng() % std::min<size_t>(mutated.size(), 256);
                for (size_t j = 0; j < 4 && at + j < mutated.size(); ++j) mutated[at + j] = (rng() & 1) ? std::byte{0xff} : std::byte{0};
            }
        }
        const auto start = std::chrono::steady_clock::now();
        try {
            if (auto stream = IByteStream::fromMemory(mutated)) {
                auto doc = HandlerRegistry{}.open(std::string(ext), *stream);
                if (doc) {
                    (void)doc->handler->read_properties(*doc);
                    (void)doc->handler->render_thumbnail(*doc, 64);
                    (void)doc->handler->render_preview(*doc, 128);
                }
            }
        } catch (const std::exception&) {
            // Handlers may surface wil::ResultException; the Shell server converts it into an HRESULT.
        }
        if (std::chrono::steady_clock::now() - start >= std::chrono::seconds(3))
            throw std::runtime_error(std::format("{}:{}: fuzz({}) round {} of seed {} took over 3 s", __FILE__, __LINE__, ext, i, seed));
    }
}
}
