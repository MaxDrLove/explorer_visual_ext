#include "t_scene_crate.h"
#include "t_scene_blobs.h"
#include <numeric>

// USDC crate files: real files written by OpenUSD, files of every readable version, the compressed encodings, layer metadata,
// cards for what cannot be decoded, damaged tables and sections, and the bounds on what a file may claim.
namespace {
using namespace tests;
using namespace tests::scene;
using namespace tests::scene::crate;

bool isBox(const Properties& p) { return p.vertices == 8 && p.triangles == 12 && hasExtent(p, 2, 4, 6); }
bool isCard(const Properties& p, std::wstring_view reason) {
    return p.triangles == 0 && hasNote(p, reason) && hasNote(p, note::noGeometry);
}

// The box of 2 x 4 x 6 under a pseudo-root with these fields; the values come from the same writer.
Buffer layerWith(CrateWriter& c, std::vector<CrateField> fields) {
    return c.file(layerRoot({meshPrim(c, "Box", box(2, 4, 6))}, std::move(fields)));
}

Buffer rawInts(const std::vector<int32_t>& values) {
    Buffer raw;
    for (const int32_t v : values) addNumber(raw, static_cast<uint32_t>(v), 4);
    return raw;
}

// The counts and indices of a shape.
struct Topology {
    std::vector<int32_t> counts, indices;
};
Topology topologyOf(const Poly& shape) {
    Topology t;
    for (const auto& face : shape.faces) {
        t.counts.push_back(static_cast<int32_t>(face.size()));
        for (const int i : face) t.indices.push_back(i);
    }
    return t;
}

// One mesh whose three arrays are whatever the caller made of them.
Buffer bareFile(CrateWriter& c, uint64_t points, uint64_t counts, uint64_t indices) {
    CrateNode mesh = def(c, "Box", "Mesh",
                         {attribute("points", points), attribute("faceVertexCounts", counts), attribute("faceVertexIndices", indices)});
    return c.file(layerRoot({std::move(mesh)}));
}

// A strip of `quads` quads whose vertex ids are shuffled, so that the deltas between indices need every width.
Poly shuffledRibbon(int quads) {
    const int columns = quads + 1;
    std::vector<int> order(static_cast<size_t>(2 * columns));
    std::iota(order.begin(), order.end(), 0);
    std::mt19937 rng(5);
    std::ranges::shuffle(order, rng);
    Poly strip;
    strip.points.assign(order.size() * 3, 0.0);
    for (int r = 0; r < 2; ++r)
        for (int k = 0; k < columns; ++k) {
            const auto at = static_cast<size_t>(order[static_cast<size_t>(r * columns + k)]) * 3;
            strip.points[at] = k;
            strip.points[at + 1] = r;
        }
    for (int k = 0; k < quads; ++k) {
        const auto a = static_cast<size_t>(k), b = static_cast<size_t>(columns + k);
        strip.faces.push_back({order[a], order[a + 1], order[b + 1], order[b]});
    }
    return strip;
}

// The box with its TOKENS section replaced by `body`.
Buffer withTokens(const BuiltCrate& built, const Buffer& body) {
    CrateSections sections = built.sections();
    sectionBody(sections, "TOKENS") = body;
    return built.writer.assemble(sections);
}
// A TOKENS section that claims `count` tokens, `raw` characters and `packed` bytes, followed by `stream`.
Buffer tokensOf(uint64_t count, uint64_t raw, uint64_t packed, const Buffer& stream) {
    Buffer body;
    addNumber(body, count, 8);
    addNumber(body, raw, 8);
    addNumber(body, packed, 8);
    addBytes(body, stream);
    return body;
}
Buffer tokenChars(const CrateTables& t) {
    Buffer chars;
    for (const auto& token : t.tokens) {
        addBytes(chars, bytes(token));
        chars.push_back(std::byte{0});
    }
    return chars;
}

// ---- Files written by OpenUSD and by the writer, every version ---------------------------------------------------------
EVE_TEST(scene_crate_files_written_by_openusd) {
    if (!available()) return;
    for (unsigned minor = 4; minor <= 10; ++minor) {
        const Buffer file = crateVersion(minor);
        for (const char* ext : {".usdc", ".usd"}) {
            const auto p = inspect(ext, file);
            const auto what = std::format("0.{} as {}\n{}", minor, ext, show(p));
            expect(p.vertices == 11 && p.triangles == 13 && hasExtent(p, 11, 2, 1.5), what);
            expect(row(p, L"Format") == std::format(L"USDC 0.{}.0", minor), what);
            expect(row(p, L"Up axis") == L"Z" && row(p, L"Meters per unit") == L"0.01", what);
            expect(row(p, L"Objects") == L"3" && row(p, L"Meshes") == L"2" && noNotes(p), what);
        }
        (void)check(".usdc", file);
    }
}

EVE_TEST(scene_crate_built_files_of_every_readable_version) {
    if (!available()) return;
    for (unsigned minor = 4; minor <= 15; ++minor)
        for (const bool packed : {false, true})
            for (const unsigned patch : {0u, 7u}) {
                auto built = builtBox(minor, packed);
                built.writer.patch = patch;
                const auto p = inspect(".usdc", built.file());
                const auto what = std::format("0.{}.{} packed {}\n{}", minor, patch, packed, show(p));
                expect(isBox(p) && noNotes(p), what);
                expect(row(p, L"Format") == std::format(L"USDC 0.{}.{}", minor, patch), what);
                expect(row(p, L"Up axis") == L"Z" && row(p, L"Objects") == L"2" && row(p, L"Meshes") == L"1", what);
            }
}

EVE_TEST(scene_crate_unsupported_versions_are_cards) {
    if (!available()) return;
    const Buffer good = boxFile();
    static constexpr std::array<std::pair<unsigned, unsigned>, 6> versions{{{0, 3}, {0, 0}, {0, 16}, {0, 255}, {1, 8}, {255, 0}}};
    for (const auto& [major, minor] : versions) {
        Buffer file = good;
        file[8] = static_cast<std::byte>(major);
        file[9] = static_cast<std::byte>(minor);
        const auto p = inspect(".usdc", file);
        const auto what = std::format("{}.{}\n{}", major, minor, show(p));
        expect(isCard(p, note::version) && !hasNote(p, note::damaged), what);
        expect(row(p, L"Format") == std::format(L"USDC {}.{}.0", major, minor), what);
        (void)check(".usdc", file);
    }
    // The header alone has no table of contents, and a shorter file has no header.
    const auto bare = inspect(".usdc", Bytes(good).first(88));
    expect(isCard(bare, note::damaged) && row(bare, L"Format") == L"USDC 0.8.0", show(bare));
    const auto tiny = inspect(".usdc", Bytes(good).first(40));
    expect(isCard(tiny, note::damaged) && row(tiny, L"Format") == L"USDC", show(tiny));
}

// ---- Layer metadata ----------------------------------------------------------------------------------------------
EVE_TEST(scene_crate_layer_metadata) {
    if (!available()) return;
    const auto read = [](const auto& fields) {
        CrateWriter c;
        return inspect(".usdc", layerWith(c, fields(c)));
    };
    const auto upAxis = [&](bool token, std::string_view text) {
        return row(read([&](CrateWriter& c) -> std::vector<CrateField> { return {{"upAxis", token ? c.tokenValue(text) : c.stringValue(text)}}; }), L"Up axis");
    };
    CHECK(upAxis(true, "Z") == L"Z" && upAxis(true, "Y") == L"Y" && upAxis(false, "X") == L"X");
    CHECK(upAxis(true, "W").empty() && upAxis(true, "y").empty());

    const auto units = [&](const auto& make) {
        return row(read([&](CrateWriter& c) -> std::vector<CrateField> { return {{"metersPerUnit", make(c)}}; }), L"Meters per unit");
    };
    CHECK(units([](CrateWriter&) { return CrateWriter::inlineFloat(vt::Double, 0.5f); }) == L"0.5");
    CHECK(units([](CrateWriter& c) { return c.stored(vt::Double, {0.01}); }) == L"0.01");
    CHECK(units([](CrateWriter&) { return CrateWriter::inlineInt(vt::Int, 2); }) == L"2");
    CHECK(units([](CrateWriter& c) { return c.stored(vt::Float, {0.25}); }) == L"0.25");
    for (const float bad : {0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()})
        CHECK(units([&](CrateWriter&) { return CrateWriter::inlineFloat(vt::Double, bad); }).empty());
    CHECK(units([](CrateWriter& c) { return c.stringValue("0.5"); }).empty());

    const auto generator = [&](bool creatorFirst, std::string_view doc) {
        return row(read([&](CrateWriter& c) -> std::vector<CrateField> {
            const CrateField creator{"customLayerData", c.dictionary({{"creator", c.stringValue("Tool 1.2")}})};
            const CrateField docs{"documentation", c.stringValue(doc)};
            return creatorFirst ? std::vector<CrateField>{creator, docs} : std::vector<CrateField>{docs, creator};
        }), L"Generator");
    };
    CHECK(generator(true, "Blender v4.0.2") == L"Tool 1.2" && generator(false, "Blender v4.0.2") == L"Tool 1.2");
    CHECK(generator(true, "A plain comment") == L"Tool 1.2");
    const auto blender = read([](CrateWriter& c) -> std::vector<CrateField> { return {{"documentation", c.stringValue("Blender v4.0.2")}}; });
    CHECK(row(blender, L"Generator") == L"Blender v4.0.2");
    const auto plain = read([](CrateWriter& c) -> std::vector<CrateField> { return {{"documentation", c.stringValue("A plain comment")}}; });
    CHECK(row(plain, L"Generator").empty());

    const auto layers = read([](CrateWriter& c) -> std::vector<CrateField> { return {{"subLayers", c.stringValue("base.usd")}}; });
    CHECK(isBox(layers) && hasNote(layers, note::references));
}

// ---- Compressed arrays -------------------------------------------------------------------------------------------
EVE_TEST(scene_crate_compressed_arrays_decode_like_raw_ones) {
    if (!available()) return;
    const Poly strip = shuffledRibbon(20000);
    const auto write = [&](bool packed, const IntPacking& how) {
        CrateWriter c;
        c.packing = how;
        return c.file(layerRoot({meshPrim(c, "Strip", strip, packed)}, {{"upAxis", c.tokenValue("Z")}}));
    };
    const Buffer plain = write(false, {});
    const Properties raw = inspect(".usdc", plain);
    expect(raw.vertices == 40002 && raw.triangles == 40000, show(raw));
    struct Variant {
        const char* name;
        IntPacking how;
    };
    const Variant variants[] = {{"default", {}}, {"int16 at least", {.width = 2}}, {"int32 only", {.width = 3}},
                                {"literals only", {.matches = false}}, {"three chunks", {.chunks = 3}}, {"zero as common delta", {.common = 0}}};
    for (const auto& [name, how] : variants) {
        const Properties p = inspect(".usdc", write(true, how));
        expect(p.vertices == raw.vertices && p.triangles == raw.triangles && p.details == raw.details, std::format("{}\n{}", name, show(p)));
    }
    CHECK(sameBits(thumbnail(".usdc", write(true, {}), 64), thumbnail(".usdc", plain, 64)));
}

EVE_TEST(scene_crate_integer_blocks_are_validated) {
    if (!available()) return;
    const Poly cube = box(2, 4, 6);
    const Topology topology = topologyOf(cube);
    std::vector<uint32_t> words;
    for (const int32_t v : topology.indices) words.push_back(static_cast<uint32_t>(v));
    const Buffer block = fastEncode(packInts(words));
    const auto sized = [&](uint64_t size) {
        Buffer payload;
        addNumber(payload, size, 8);
        addBytes(payload, block);
        return payload;
    };
    const auto damagedBy = [&](uint64_t declared, const Buffer& payload) {
        CrateWriter c;
        const uint64_t indices = c.packedInts(declared, payload);
        return inspect(".usdc", bareFile(c, c.points(cube.points), c.ints(topology.counts), indices));
    };
    // The same block with an honest header decodes.
    CHECK(isBox(damagedBy(topology.indices.size(), sized(block.size()))));
    for (const auto& [what, p] : {std::pair{"huge size", damagedBy(topology.indices.size(), sized(uint64_t{1} << 40))},
                                  {"size below the block", damagedBy(topology.indices.size(), sized(block.size() - 4))},
                                  {"more values than the block holds", damagedBy(5000, sized(block.size()))}})
        expect(isCard(p, note::damaged), std::format("{}\n{}", what, show(p)));

    // The packed flag means nothing before 0.5 and below 16 elements: those arrays are raw.
    for (const unsigned minor : {4u, 5u, 8u}) {
        CrateWriter c(minor);
        const uint64_t points = c.points(cube.points);
        const uint64_t counts = c.array(vt::Int, rawInts(topology.counts), topology.counts.size(), packedBit);
        const uint64_t indices = minor == 4 ? c.array(vt::Int, rawInts(topology.indices), topology.indices.size(), packedBit)
                                            : c.ints(topology.indices, true);
        const auto p = inspect(".usdc", bareFile(c, points, counts, indices));
        expect(isBox(p), std::format("0.{}\n{}", minor, show(p)));
    }
}

EVE_TEST(scene_crate_lz4_streams_in_every_section) {
    if (!available()) return;
    CrateWriter c;
    std::mt19937 rng(9);
    std::string noise(3000, 'a');
    for (char& ch : noise) ch = static_cast<char>('a' + rng() % 26);
    const CrateNode root = layerRoot({meshPrim(c, "Box", box(2, 4, 6)), def(c, std::string(5000, 'x'), "Scope"),
                                      def(c, "abc" + std::string(1500, 'c'), "Scope"), def(c, noise, "Scope")},
                                     {{"upAxis", c.tokenValue("Z")}});
    const CrateTables tables = c.tables(root);
    const std::vector<IntPacking> variants{{.matches = false}, {}, {.chunks = 1}, {.chunks = 3}, {.chunks = 7}, {.width = 3, .chunks = 2}};
    std::vector<size_t> sizes;
    for (const auto& how : variants) {
        const Buffer file = c.assemble(CrateWriter::encode(tables, how));
        sizes.push_back(file.size());
        const auto p = inspect(".usdc", file);
        const auto what = std::format("matches {} chunks {}\n{}", how.matches, how.chunks, show(p));
        expect(isBox(p) && row(p, L"Objects") == L"4" && row(p, L"Meshes") == L"1", what);
    }
    CHECK(sizes[1] < sizes[0]);
}

// ---- Unsupported encodings ---------------------------------------------------------------------------------------
EVE_TEST(scene_crate_unsupported_encodings_are_cards) {
    if (!available()) return;
    const Poly cube = box(2, 4, 6);
    const Topology topology = topologyOf(cube);
    const auto attempt = [&](const auto& make) {
        CrateWriter c;
        const auto [points, counts, indices] = make(c);
        return inspect(".usdc", bareFile(c, points, counts, indices));
    };
    const auto good = [&](CrateWriter& c) { return std::array<uint64_t, 3>{c.points(cube.points), c.ints(topology.counts), c.ints(topology.indices)}; };
    CHECK(isBox(attempt(good)));
    const auto bad = [&](const char* what, auto broken) {
        const auto p = attempt([&](CrateWriter& c) {
            auto set = good(c);
            broken(c, set);
            return set;
        });
        expect(isCard(p, note::encoding), std::format("{}\n{}", what, show(p)));
    };
    bad("compressed points", [&](CrateWriter& c, auto& set) { set[0] = c.points(cube.points, vt::Vec3f, packedBit); });
    bad("edited points", [&](CrateWriter& c, auto& set) { set[0] = c.points(cube.points, vt::Vec3f, editBit); });
    bad("inlined points", [](CrateWriter&, auto& set) { set[0] = CrateWriter::inlineComponents(vt::Vec3f, {1, 2, 3}); });
    bad("points that are not an array", [&](CrateWriter& c, auto& set) { set[0] = c.stored(vt::Vec3f, {1, 2, 3}); });
    bad("float points", [&](CrateWriter& c, auto& set) { set[0] = c.array(vt::Float, rawInts({0, 0, 0}), 3); });
    bad("counts that are not an array", [&](CrateWriter& c, auto& set) { set[1] = c.stored(vt::Int, {4}); });
    bad("float counts", [&](CrateWriter& c, auto& set) { set[1] = c.array(vt::Float, rawInts(topology.counts), topology.counts.size()); });
    bad("inlined indices", [](CrateWriter&, auto& set) { set[2] = CrateWriter::inlineInt(vt::Int, 3); });
    bad("edited indices", [&](CrateWriter& c, auto& set) { set[2] = c.ints(topology.indices, false, editBit); });
}

// ---- Damaged tables and sections ---------------------------------------------------------------------------------
EVE_TEST(scene_crate_broken_tables_are_cards) {
    if (!available()) return;
    const BuiltCrate built = builtBox();
    struct Damage {
        const char* what;
        void (*apply)(CrateTables&);
    };
    // The entries are 0 the pseudo-root, 1 Root, 2 Box, 3 points, 4 faceVertexCounts, 5 faceVertexIndices.
    const Damage damages[] = {
        {"path id out of range", [](CrateTables& t) { t.pathIds[3] = 999; }},
        {"repeated path id", [](CrateTables& t) { t.pathIds[4] = t.pathIds[3]; }},
        {"jump to a sibling far away", [](CrateTables& t) { t.pathJumps[1] = 1000; }},
        {"last entry with a sibling", [](CrateTables& t) { t.pathJumps.back() = 0; }},
        {"prim token out of range", [](CrateTables& t) { t.pathElements[2] = 9999; }},
        {"property token out of range", [](CrateTables& t) { t.pathElements[3] = static_cast<uint32_t>(-9999); }},
        {"spec path out of range", [](CrateTables& t) { t.specPaths[2] = 999; }},
        {"spec field set out of range", [](CrateTables& t) { t.specSets[1] = 999; }},
        {"field token out of range", [](CrateTables& t) { t.fieldTokens[0] = 9999; }},
        {"path total below the entries", [](CrateTables& t) { t.pathTotal = 2; }},
        {"no tokens", [](CrateTables& t) { t.tokens.clear(); }},
    };
    for (const auto& damage : damages) {
        CrateTables t = built.tables;
        damage.apply(t);
        const Buffer file = built.writer.assemble(CrateWriter::encode(t));
        const auto p = inspect(".usdc", file);
        expect(isCard(p, note::damaged), std::format("{}\n{}", damage.what, show(p)));
        (void)check(".usdc", file);
    }
    // No specs at all is an empty scene, not a damaged one.
    CrateTables empty = built.tables;
    empty.specPaths.clear();
    empty.specSets.clear();
    empty.specKinds.clear();
    const auto none = inspect(".usdc", built.writer.assemble(CrateWriter::encode(empty)));
    CHECK(none.triangles == 0 && hasNote(none, note::noGeometry) && !hasNote(none, note::damaged));
}

EVE_TEST(scene_crate_container_is_validated) {
    if (!available()) return;
    const BuiltCrate built = builtBox();
    const Buffer good = built.file();
    const auto ranges = crateToc(good);
    expect(ranges.size() == 6, "six sections");
    const uint64_t toc = numberAt(good, 16, 8);
    const auto damaged = [&](const Buffer& file, const std::string& what) {
        const auto p = inspect(".usdc", file);
        expect(isCard(p, note::damaged), what + "\n" + show(p));
    };
    const std::vector<uint64_t> offsets{0, 87, 88, good.size() - 7, good.size(), good.size() + 1000, uint64_t{1} << 62, uint64_t{1} << 63, ~uint64_t{0}};
    for (const uint64_t offset : offsets) {
        Buffer file = good;
        put(file, 16, offset, 8);
        damaged(file, std::format("table of contents at {}", offset));
    }
    for (const uint64_t count : {uint64_t{0}, uint64_t{65}, uint64_t{1} << 40}) {
        Buffer file = good;
        put(file, static_cast<size_t>(toc), count, 8);
        damaged(file, std::format("{} sections", count));
    }
    for (size_t omitted = 0; omitted < 6; ++omitted) {
        CrateSections sections = built.sections();
        sections.erase(sections.begin() + static_cast<std::ptrdiff_t>(omitted));
        damaged(built.writer.assemble(sections), "missing " + ranges[omitted].name);
    }
    for (const auto& range : ranges)
        for (const uint64_t start : {uint64_t{87}, uint64_t{good.size()}, uint64_t{1} << 62, ~uint64_t{0}}) {
            Buffer file = good;
            put(file, range.entry + 16, start, 8);
            damaged(file, std::format("{} starts at {}", range.name, start));
        }
    for (const auto& range : ranges)
        for (const uint64_t size : {uint64_t{good.size()}, uint64_t{1} << 62, ~uint64_t{0}}) {
            Buffer file = good;
            put(file, range.entry + 24, size, 8);
            damaged(file, std::format("{} is {} bytes", range.name, size));
        }
    // A section nobody knows is skipped; when a name repeats the last entry is the one that counts.
    CrateSections extra = built.sections();
    extra.emplace_back("JUNK", Buffer(16, std::byte{7}));
    CHECK(isBox(inspect(".usdc", built.writer.assemble(extra))));
    const Buffer specs = sectionBody(extra, "SPECS");
    extra.emplace_back("SPECS", specs);
    CHECK(isBox(inspect(".usdc", built.writer.assemble(extra))));
    extra.emplace_back("TOKENS", Buffer(24));
    damaged(built.writer.assemble(extra), "an empty TOKENS section at the end");
}

// ---- Size limits and bombs ---------------------------------------------------------------------------------------
EVE_TEST(scene_crate_declared_sizes_are_bounded) {
    if (!available()) return;
    const BuiltCrate built = builtBox();
    const auto patched = [&](const char* section, size_t at, uint64_t value) {
        CrateSections sections = built.sections();
        put(sectionBody(sections, section), at, value, 8);
        return inspect(".usdc", built.writer.assemble(sections));
    };
    struct Claim {
        const char* section;
        size_t at;
    };
    for (const Claim claim : {Claim{"TOKENS", 0}, Claim{"TOKENS", 8}, Claim{"STRINGS", 0}, Claim{"FIELDS", 0}, Claim{"FIELDSETS", 0},
                              Claim{"PATHS", 0}, Claim{"SPECS", 0}}) {
        const auto p = patched(claim.section, claim.at, uint64_t{1} << 40);
        expect(isCard(p, note::tooLarge), std::format("{} at {}\n{}", claim.section, claim.at, show(p)));
    }
    const auto overlong = patched("PATHS", 8, uint64_t{1} << 40);
    CHECK(isCard(overlong, note::damaged));

    const Poly cube = box(2, 4, 6);
    const Topology topology = topologyOf(cube);
    const auto arrays = [&](unsigned minor, auto make) {
        CrateWriter c(minor);
        const auto [points, counts, indices] = make(c);
        return inspect(".usdc", bareFile(c, points, counts, indices));
    };
    const auto withPoints = [&](uint64_t count, unsigned minor) {
        return arrays(minor, [&](CrateWriter& c) { return std::array<uint64_t, 3>{c.array(vt::Vec3f, {}, count), c.ints(topology.counts), c.ints(topology.indices)}; });
    };
    const auto withIndices = [&](uint64_t count) {
        return arrays(8, [&](CrateWriter& c) { return std::array<uint64_t, 3>{c.points(cube.points), c.ints(topology.counts), c.array(vt::Int, {}, count)}; });
    };
    CHECK(isCard(withPoints(uint64_t{1} << 40, 8), note::tooLarge));
    CHECK(isCard(withPoints(10'000'000, 8), note::tooLarge));
    CHECK(isCard(withPoints(0xFFFFFFFF, 5), note::tooLarge));
    CHECK(isCard(withPoints(5'000'000, 8), note::damaged));
    CHECK(isCard(withIndices(uint64_t{1} << 40), note::tooLarge));
    CHECK(isCard(withIndices(20'000'000), note::damaged));

    // A stream that claims 300 MiB is refused without being read.
    const auto stream = std::make_shared<HugeStream>(boxFile(), uint64_t{300} << 20);
    auto doc = take(HandlerRegistry{}.open(".usdc", stream));
    doc.language = take(Language::parse("en"));
    const auto p = take(doc.handler->read_properties(doc));
    CHECK(hasNote(p, note::tooLarge) && hasNote(p, note::noGeometry) && row(p, L"Format") == L"USDC" && p.triangles == 0);
    validate(take(doc.handler->render_thumbnail(doc, 96)), 96);
    validate(take(doc.handler->render_preview(doc, 200)), 200);
    CHECK(stream->requested < (1u << 20));
}

EVE_TEST(scene_crate_lz4_bombs_are_bounded) {
    if (!available()) return;
    const BuiltCrate built = builtBox();
    const auto count = built.tables.tokens.size();
    const auto damaged = [&](const char* what, uint64_t raw, const Buffer& stream) {
        const auto p = inspect(".usdc", withTokens(built, tokensOf(count, raw, stream.size(), stream)));
        expect(isCard(p, note::damaged), std::format("{}\n{}", what, show(p)));
    };
    const auto one = [](std::initializer_list<std::byte> head) { return Buffer(head); };
    const std::string_view closing = "xxxxx";

    damaged("a 90 MiB claim with nothing behind it", uint64_t{90} << 20, one({std::byte{0}, std::byte{0}}));
    Buffer endless = one({std::byte{0}, std::byte{0xF0}});
    endless.insert(endless.end(), 2000, std::byte{0xFF});
    damaged("a literal length that never ends", 100, endless);
    Buffer overrun = one({std::byte{0}});
    lz4Sequence(overrun, bytes("ab"), 100000, 1);
    lz4Sequence(overrun, bytes(closing));
    damaged("a match longer than the output", 10, overrun);
    Buffer zero = one({std::byte{0}});
    lz4Sequence(zero, bytes("abcd"), 4, 0);
    lz4Sequence(zero, bytes(closing));
    damaged("offset 0", 13, zero);
    Buffer before = one({std::byte{0}});
    lz4Sequence(before, bytes("ab"), 4, 9);
    lz4Sequence(before, bytes(closing));
    damaged("an offset before the start", 11, before);
    damaged("half an offset", 10, one({std::byte{0}, std::byte{0x14}, std::byte{'a'}, std::byte{1}}));
    damaged("255 chunks and no data", 10, one({std::byte{255}}));
    damaged("a negative chunk size", 10, one({std::byte{1}, std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF}, std::byte{0}}));
    damaged("a chunk larger than the section", 10, one({std::byte{1}, std::byte{0xFF}, std::byte{0xFF}, std::byte{0}, std::byte{0}, std::byte{0}}));
    damaged("an empty stream", 10, Buffer{});

    // A run of 4 MiB costs a few bytes and is fine.
    constexpr size_t run = size_t{4} << 20;
    Buffer chars = tokenChars(built.tables);
    Buffer literals = chars;
    literals.push_back(std::byte{'x'});
    Buffer stream = one({std::byte{0}});
    lz4Sequence(stream, literals, run - 5, 1);
    lz4Sequence(stream, Bytes(reinterpret_cast<const std::byte*>("xxxx\0"), 5));
    const auto start = std::chrono::steady_clock::now();
    const auto p = inspect(".usdc", withTokens(built, tokensOf(count + 1, chars.size() + run + 1, stream.size(), stream)));
    CHECK(isBox(p) && noNotes(p) && std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
}

EVE_TEST(scene_crate_deep_hierarchy_is_bounded) {
    if (!available()) return;
    const auto drawn = inspect(".usdc", deepFile(32));
    CHECK(drawn.triangles == 12 && row(drawn, L"Objects") == L"33" && !hasNote(drawn, note::partial));
    for (const size_t depth : {size_t{33}, size_t{5000}, size_t{100000}}) {
        const auto p = inspect(".usdc", deepFile(depth));
        expect(isCard(p, note::partial) && row(p, L"Objects") == L"33", std::format("{} levels\n{}", depth, show(p)));
    }
}

EVE_TEST(scene_crate_labels_are_translated_to_french) {
    if (!available()) return;
    CrateWriter c;
    const Buffer file = layerWith(c, {{"upAxis", c.tokenValue("Y")}, {"metersPerUnit", c.stored(vt::Double, {0.01})},
                                      {"documentation", c.stringValue("Blender v4.2")}, {"subLayers", c.stringValue("base.usd")}});
    auto doc = openFrench(".usdc", file);
    const auto p = take(doc.handler->read_properties(doc));
    CHECK(row(p, L"G\u00e9om\u00e9trie") == L"8 sommets | 12 triangles");
    CHECK(row(p, L"Bo\u00eete englobante") == L"X 2 \u00d7 Y 4 \u00d7 Z 6");
    CHECK(row(p, L"Axe vertical") == L"Y" && row(p, L"M\u00e8tres par unit\u00e9") == L"0.01");
    CHECK(row(p, L"Objets") == L"1" && row(p, L"Maillages") == L"1" && row(p, L"G\u00e9n\u00e9rateur") == L"Blender v4.2");
    const auto has = [](const Properties& found, std::wstring_view sentence) {
        return std::ranges::any_of(found.details, [&](const auto& detail) { return detail.second == sentence; });
    };
    CHECK(has(p, L"Les r\u00e9f\u00e9rences et variantes ne sont pas suivies"));
    for (const auto* english : {L"Geometry", L"Bounding box", L"Up axis", L"Meters per unit", L"Objects", L"Meshes", L"Generator"})
        CHECK(row(p, english).empty());

    Buffer version = boxFile();
    version[9] = std::byte{99};
    auto versionDoc = openFrench(".usdc", version);
    const auto card = take(versionDoc.handler->read_properties(versionDoc));
    CHECK(has(card, L"Version de fichier non prise en charge") && has(card, L"Aucun maillage ni forme trouv\u00e9"));
    const Buffer good = boxFile();
    auto damagedDoc = openFrench(".usdc", Bytes(good).first(88));
    const auto damaged = take(damagedDoc.handler->read_properties(damagedDoc));
    CHECK(has(damaged, L"Certaines donn\u00e9es sont endommag\u00e9es ou tronqu\u00e9es"));
}

// ---- Truncation and fuzzing --------------------------------------------------------------------------------------
EVE_TEST(scene_crate_truncation) {
    if (!available()) return;
    for (const unsigned minor : {4u, 5u, 8u}) survive_truncation(".usdc", crateVersion(minor));
    survive_truncation(".usdc", boxFile(8, true));
    survive_truncation(".usdc", boxFile(5, true));
}

EVE_TEST(scene_crate_fuzz) {
    if (!available()) return;
    uint32_t seed = 3;
    for (const Buffer& sample : {crateVersion(4), crateVersion(8), boxFile(8, true), boxFile(5)}) {
        fuzz(".usdc", sample, 60, seed);
        fuzzFields(".usdc", sample, 100, seed++);
    }
}

// Ten thousand damaged files through the decoders: bytes flipped inside the sections and the table of contents, tables that
// were re-encoded with random integer packings and damage, and LZ4 streams that are random or valid.
EVE_TEST(scene_crate_decoders_survive_ten_thousand_mutations) {
    if (!available()) return;
    static constexpr uint64_t extremes[] = {0, 1, 2, 3, 15, 16, 255, 256, 0x7FFF, 0xFFFF, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF,
                                            0x100000000, 0x7FFFFFFFFFFFFFFF, 0xFFFFFFFFFFFFFFFF};
    const Language english = take(Language::parse("en"));
    HandlerRegistry registry;
    std::mt19937 rng(20240607);
    size_t accepted = 0, decoded = 0;
    const auto run = [&](const Buffer& file, int round, const char* kind) -> std::optional<Properties> {
        const auto start = std::chrono::steady_clock::now();
        std::optional<Properties> found;
        try {
            if (auto stream = IByteStream::fromMemory(file))
                if (auto doc = registry.open(".usdc", *stream)) {
                    doc->language = english;
                    if (auto p = doc->handler->read_properties(*doc)) {
                        ++accepted;
                        if (p->triangles) ++decoded;
                        found = std::move(*p);
                    }
                    if (round % 200 == 0) (void)doc->handler->render_thumbnail(*doc, 64);
                }
        } catch (const std::exception&) {
        }
        expect(std::chrono::steady_clock::now() - start < std::chrono::seconds(3), std::format("{} round {} took too long", kind, round));
        return found;
    };

    const std::vector<Buffer> samples{crateVersion(8), crateVersion(4), boxFile(8, true), boxFile(5, true), boxFile(8)};
    for (int round = 0; round < 5000; ++round) {
        Buffer mutated = samples[static_cast<size_t>(round) % samples.size()];
        const auto toc = crateToc(mutated);
        for (auto edits = 1 + rng() % 4; edits--;) {
            size_t at = rng() % mutated.size();
            if (!toc.empty() && rng() % 4 != 0) {
                const CrateRange& range = toc[rng() % toc.size()];
                if (rng() % 3 == 0) at = range.entry + rng() % 32;
                else if (range.size && range.start + range.size <= mutated.size()) at = static_cast<size_t>(range.start + rng() % range.size);
            }
            at = std::min(at, mutated.size() - 1);
            switch (rng() % 5) {
            case 0: mutated[at] ^= static_cast<std::byte>(1u << (rng() % 8)); break;
            case 1: mutated[at] = static_cast<std::byte>(rng()); break;
            case 2: mutated[at] = static_cast<std::byte>(rng() % 2 ? 0xFF : 0x00); break;
            case 3:
                if (at + 8 <= mutated.size()) put(mutated, at, extremes[rng() % std::size(extremes)], 8);
                break;
            default:
                if (at + 4 <= mutated.size()) put(mutated, at, extremes[rng() % std::size(extremes)], 4);
                break;
            }
        }
        (void)run(mutated, round, "bytes");
    }

    // Tables re-encoded with random packings: untouched ones must decode like the original, damaged ones must not hang.
    const BuiltCrate built = builtBox();
    const auto baseline = inspect(".usdc", built.file());
    expect(isBox(baseline), show(baseline));
    for (int round = 0; round < 3000; ++round) {
        CrateTables t = built.tables;
        const bool intact = round % 2 == 0;
        if (!intact) {
            std::vector<uint32_t>* columns[] = {&t.strings, &t.fieldTokens, &t.fieldSets, &t.pathIds, &t.pathElements,
                                                &t.pathJumps, &t.specPaths, &t.specSets, &t.specKinds};
            for (auto edits = 1 + rng() % 3; edits--;) {
                auto& column = *columns[rng() % std::size(columns)];
                if (column.empty()) continue;
                const uint64_t value = rng() % 3 ? extremes[rng() % std::size(extremes)] : rng() % 12;
                column[rng() % column.size()] = static_cast<uint32_t>(value);
            }
            if (rng() % 8 == 0) t.pathTotal = std::array<uint64_t, 5>{0, 1, 5, 7, 5000}[rng() % 5];
        }
        IntPacking how;
        how.width = 1 + static_cast<int>(rng() % 3);
        how.matches = rng() % 2 == 0;
        how.chunks = rng() % 4 == 0 ? static_cast<unsigned>(1 + rng() % 7) : 0;
        if (rng() % 3 == 0) how.common = static_cast<int32_t>(rng() % 5) - 2;
        const auto p = run(built.writer.assemble(CrateWriter::encode(t, how)), round, "tables");
        if (intact) expect(p && p->details == baseline.details && isBox(*p), std::format("intact tables, round {}", round));
    }

    // Random and valid LZ4 streams as the token text.
    const Buffer chars = tokenChars(built.tables);
    const auto count = built.tables.tokens.size();
    for (int round = 0; round < 2000; ++round) {
        Buffer stream;
        if (round % 2 == 0) {
            stream.resize(1 + rng() % 64);
            for (auto& b : stream) b = static_cast<std::byte>(rng());
            stream[0] = static_cast<std::byte>(rng() % 4);
            (void)run(withTokens(built, tokensOf(count, 1 + rng() % 300, stream.size(), stream)), round, "lz4");
        } else {
            stream = fastEncode(chars, rng() % 2 == 0, rng() % 3 ? static_cast<unsigned>(1 + rng() % 7) : 0);
            const auto p = run(withTokens(built, tokensOf(count, chars.size(), stream.size(), stream)), round, "lz4");
            expect(p && isBox(*p), std::format("valid token stream, round {}", round));
        }
    }
    CHECK(accepted > 0 && decoded > 0);
}

}
