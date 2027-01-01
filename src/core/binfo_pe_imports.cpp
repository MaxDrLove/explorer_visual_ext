#include "binfo_pe.h"

namespace eve::binfo::detail {
namespace {
constexpr uint64_t thunkBudget = 4 * maxThunks;   // imported functions counted in one file
constexpr size_t nameLimit = 260;

enum class Kind { normal, delayed, bound };

struct Function {
    bool ordinal{}, unreadable{};
    uint32_t hint{}, number{};
    std::string name;
};
struct Library {
    std::string name;
    Kind kind{};
    bool alsoBound{};       // a regular import that the bound import directory names too
    bool known{true};       // false for a name only the bound import directory gives: its functions are not listed there
    uint64_t functions{};   // every entry of its thunk array, listed or not
    std::vector<Function> rows;
};

bool sameName(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::ranges::equal(a, b, [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); });
}

bool endsWithNoCase(std::string_view text, std::string_view tail) {
    return text.size() >= tail.size() && sameName(text.substr(text.size() - tail.size()), tail);
}

// Counts the entries of the zero-terminated thunk array at `rva` and keeps the first `keep` of them with their names.
// `rebase` is the image base to take off the name pointers of old delay-load tables, which hold virtual addresses.
uint64_t walkThunks(Context& ctx, uint64_t rva, size_t keep, uint64_t& budget, std::vector<Function>& rows, uint64_t rebase = 0) {
    const size_t width = ctx.pe.pe64 ? 8 : 4;
    constexpr size_t batch = 2048;
    uint64_t count = 0;
    while (count < maxThunks && budget) {
        const Blob chunk = ctx.at(rva + count * width, batch * width);
        const size_t entries = chunk.size() / width;
        if (!entries) {
            ctx.partial = true;   // unreadable, or the file ends before the terminator
            return count;
        }
        for (size_t i = 0; i < entries; ++i) {
            const uint64_t value = width == 8 ? chunk.u64(i * 8) : chunk.u32(i * 4);
            if (!value) return count;
            if (count >= maxThunks || !budget) {
                ctx.partial = true;
                return count;
            }
            ++count;
            --budget;
            if (rows.size() >= keep) continue;
            Function f;
            if ((value >> (width * 8 - 1)) & 1) {
                f.ordinal = true;
                f.number = static_cast<uint32_t>(value & 0xffff);
            } else {
                const uint64_t target = value & 0x7fffffff;
                const Blob entry = ctx.at(rebase && target >= rebase ? target - rebase : target, 2 + textLimit + 1);
                if (entry.size() < 3) {
                    f.unreadable = true;
                    ctx.partial = true;
                } else {
                    f.hint = entry.u16(0);
                    f.name = entry.clipped(2, textLimit);
                }
            }
            rows.push_back(std::move(f));
        }
        if (ctx.reader.expired()) {
            ctx.partial = true;
            return count;
        }
    }
    if (count >= maxThunks) ctx.partial = true;
    return count;
}

void regularImports(Context& ctx, std::vector<Library>& out, uint64_t& rowsLeft, uint64_t& budget) {
    const auto& dir = ctx.pe.dir(dirImport);
    if (!dir.address) return;
    const Blob table = ctx.at(dir.address, (maxDescriptors + 1) * 20);
    for (size_t i = 0;; ++i) {
        if (i == maxDescriptors || !table.has(i * 20, 20)) {
            ctx.partial = true;   // no terminator within what may be read
            break;
        }
        const uint32_t nameRva = table.u32(i * 20 + 12);
        if (!nameRva) break;
        if (ctx.reader.expired()) {
            ctx.partial = true;
            break;
        }
        Library lib;
        lib.name = ctx.text(nameRva, nameLimit);
        const uint32_t thunks = table.u32(i * 20) ? table.u32(i * 20) : table.u32(i * 20 + 16);
        lib.functions = walkThunks(ctx, thunks, static_cast<size_t>(std::min<uint64_t>(listedPerLibrary, rowsLeft)), budget, lib.rows);
        rowsLeft -= lib.rows.size();
        out.push_back(std::move(lib));
    }
}

void delayImports(Context& ctx, std::vector<Library>& out, uint64_t& rowsLeft, uint64_t& budget) {
    const auto& dir = ctx.pe.dir(dirDelayImport);
    if (!dir.address) return;
    const Blob table = ctx.at(dir.address, (maxDescriptors + 1) * 32);
    const uint64_t base = ctx.pe.imageBase;
    for (size_t i = 0;; ++i) {
        if (i == maxDescriptors || !table.has(i * 32, 32)) {
            ctx.partial = true;
            break;
        }
        const uint32_t attributes = table.u32(i * 32);
        // Old linkers wrote virtual addresses, new ones RVAs (bit 0).
        auto rva = [&](uint32_t value) -> uint64_t { return (attributes & 1) ? value : value >= base ? value - base : 0; };
        if (!table.u32(i * 32 + 4)) break;
        if (ctx.reader.expired()) {
            ctx.partial = true;
            break;
        }
        Library lib;
        lib.kind = Kind::delayed;
        lib.name = ctx.text(rva(table.u32(i * 32 + 4)), nameLimit);
        lib.functions = walkThunks(ctx, rva(table.u32(i * 32 + 16)), static_cast<size_t>(std::min<uint64_t>(listedPerLibrary, rowsLeft)), budget, lib.rows,
                                   (attributes & 1) ? 0 : base);
        rowsLeft -= lib.rows.size();
        out.push_back(std::move(lib));
    }
}

void boundImports(Context& ctx, std::vector<Library>& libraries) {
    const auto& dir = ctx.pe.dir(dirBoundImport);
    if (!dir.address || !dir.size) return;
    const Blob table = ctx.at(dir.address, std::min<uint64_t>(dir.size, 64 * 1024));
    size_t at = 0;
    for (size_t n = 0; n < maxDescriptors && table.has(at, 8); ++n) {
        const uint32_t stamp = table.u32(at);
        const uint32_t nameAt = table.u16(at + 4), forwarders = table.u16(at + 6);
        if (!stamp && !nameAt && !forwarders) return;
        const std::string name(table.cstring(nameAt, nameLimit));
        at += 8 + uint64_t{forwarders} * 8;
        if (name.empty()) continue;
        auto same = std::ranges::find_if(libraries, [&](const Library& l) { return l.kind == Kind::normal && !l.alsoBound && sameName(l.name, name); });
        if (same != libraries.end()) {
            same->alsoBound = true;
        } else {
            Library lib;
            lib.name = name;
            lib.kind = Kind::bound;
            lib.known = false;
            libraries.push_back(std::move(lib));
        }
    }
}

// A name for display: the readable form of a C++ name goes first and the decorated one is kept for its own column.
struct Shown {
    std::wstring name, decorated;
};

Shown show(Undecorator& undecorate, const std::string& name) {
    Shown out{ansi(name), {}};
    if (!name.empty() && name[0] == '?' && name.size() < textLimit) {
        if (auto plain = undecorate(name); !plain.empty() && plain != out.name) {
            out.decorated = std::move(out.name);
            out.name = std::move(plain);
        }
    }
    return out;
}

std::wstring kindText(const Words& w, const Library& lib) {
    if (lib.kind == Kind::delayed) return w.t(L"Delay-load");
    if (lib.kind == Kind::bound) return w.t(L"Bound");
    return w.t(lib.alsoBound ? L"Normal (bound)" : L"Normal");
}

Block functionsBlock(Context& ctx, const Library& lib) {
    const auto& w = ctx.words;
    Block block;
    const auto name = ansi(lib.name, nameLimit);
    block.title = w.fill(lib.kind == Kind::delayed ? L"Functions imported from {} (delay-load)" : L"Functions imported from {}", {name});
    std::vector<Shown> shown;
    shown.reserve(lib.rows.size());
    bool anyDecorated = false;
    for (const auto& f : lib.rows) {
        if (f.ordinal) shown.push_back({L"#" + std::to_wstring(f.number), {}});
        else if (f.unreadable) shown.push_back({L"?", {}});
        else shown.push_back(show(ctx.names, f.name));
        anyDecorated = anyDecorated || !shown.back().decorated.empty();
    }
    block.table.head = {w.t(L"Hint"), w.t(L"Name")};
    block.table.right = {true, false};
    if (anyDecorated) block.table.head.push_back(w.t(L"Decorated"));
    block.table.rows.reserve(lib.rows.size());
    for (size_t i = 0; i < lib.rows.size(); ++i) {
        const auto& f = lib.rows[i];
        std::vector<std::wstring> row{f.ordinal || f.unreadable ? L"" : std::to_wstring(f.hint), shown[i].name};
        if (anyDecorated) row.push_back(shown[i].decorated);
        block.table.rows.push_back(std::move(row));
    }
    block.table.omitted = static_cast<size_t>(lib.functions - lib.rows.size());
    return block;
}
}

void importBlocks(Context& ctx, std::vector<Block>& out) {
    const auto& w = ctx.words;
    std::vector<Library> libraries;
    uint64_t rowsLeft = listedFunctions, budget = thunkBudget;
    regularImports(ctx, libraries, rowsLeft, budget);
    delayImports(ctx, libraries, rowsLeft, budget);
    boundImports(ctx, libraries);
    if (libraries.empty()) return;

    uint64_t functions = 0;
    for (const auto& lib : libraries) {
        functions += lib.functions;
        if (lib.kind != Kind::normal) continue;
        const bool kernel = sameName(lib.name, "ntoskrnl.exe") || sameName(lib.name, "hal.dll") || sameName(lib.name, "ntkrnlpa.exe") ||
                            sameName(lib.name, "ntkrnlmp.exe") || endsWithNoCase(lib.name, ".sys");
        ctx.driverImports = ctx.driverImports || kernel;
    }

    Block overview;
    overview.title = w.t(L"Imported libraries");
    overview.fields.push_back({w.t(L"Libraries"), w.number(libraries.size())});
    overview.fields.push_back({w.t(L"Functions"), w.number(functions)});
    overview.table.head = {w.t(L"Library"), w.t(L"Functions"), w.t(L"Kind")};
    overview.table.right = {false, true, false};
    const size_t listed = std::min(libraries.size(), listedLibraries);
    for (size_t i = 0; i < listed; ++i) {
        const auto& lib = libraries[i];
        overview.table.rows.push_back({ansi(lib.name, nameLimit), lib.known ? w.number(lib.functions) : std::wstring(), kindText(w, lib)});
    }
    overview.table.omitted = libraries.size() - listed;
    if (overview.table.omitted) ctx.partial = true;
    out.push_back(std::move(overview));

    for (size_t i = 0; i < listed; ++i) {
        const auto& lib = libraries[i];
        if (!lib.functions) continue;
        out.push_back(functionsBlock(ctx, lib));
        if (out.back().table.omitted) ctx.partial = true;
    }
}

std::optional<Block> exportsBlock(Context& ctx) {
    const auto& w = ctx.words;
    const auto& dir = ctx.pe.dir(dirExport);
    if (!dir.address) return std::nullopt;
    const Blob head = ctx.at(dir.address, 40);
    if (head.size() < 40) {
        ctx.partial = true;
        return std::nullopt;
    }
    const uint32_t base = head.u32(16), declaredFunctions = head.u32(20), declaredNames = head.u32(24);
    if (!declaredFunctions) return std::nullopt;
    const uint64_t functions = std::min<uint64_t>(declaredFunctions, maxExports), names = std::min<uint64_t>(declaredNames, maxExports);
    if (declaredFunctions > maxExports || declaredNames > maxExports) ctx.partial = true;

    const Blob entries = ctx.at(head.u32(28), functions * 4);
    const Blob nameTable = ctx.at(head.u32(32), names * 4), ordinalTable = ctx.at(head.u32(36), names * 2);
    const size_t entryCount = entries.size() / 4, nameCount = std::min(nameTable.size() / 4, ordinalTable.size() / 2);
    if (entryCount < functions || nameCount < names) ctx.partial = true;

    // Each name belongs to the function its ordinal index points at; a function may have none (export by ordinal).
    std::vector<uint32_t> nameOf(entryCount, 0);
    for (size_t j = 0; j < nameCount; ++j) {
        const uint32_t index = ordinalTable.u16(j * 2);
        if (index < entryCount && !nameOf[index]) nameOf[index] = nameTable.u32(j * 4);
    }

    struct Row {
        uint64_t ordinal;
        uint32_t rva;
        std::string name, forward;
    };
    std::vector<Row> rows;
    rows.reserve(std::min(entryCount, listedExports));
    uint64_t exported = 0;
    for (size_t i = 0; i < entryCount; ++i) {
        const uint32_t rva = entries.u32(i * 4);
        if (!rva) continue;
        ++exported;
        if (rows.size() >= listedExports) continue;
        if ((i & 255) == 255 && ctx.reader.expired()) {
            ctx.partial = true;
            break;
        }
        Row row{uint64_t{base} + i, rva, {}, {}};
        if (rva >= dir.address && rva - dir.address < dir.size) row.forward = ctx.text(rva, 256);
        if (nameOf[i]) row.name = ctx.text(nameOf[i], textLimit);
        rows.push_back(std::move(row));
    }
    if (!exported) return std::nullopt;

    Block block;
    block.title = w.t(L"Exports");
    if (const auto own = ctx.text(head.u32(12), nameLimit); !own.empty()) block.fields.push_back({w.t(L"Export name"), ansi(own, nameLimit)});
    block.fields.push_back({w.t(L"Ordinal base"), std::to_wstring(base)});
    block.fields.push_back({w.t(L"Functions"), w.number(exported)});
    block.fields.push_back({w.t(L"Names"), w.number(declaredNames)});

    std::vector<Shown> shown;
    shown.reserve(rows.size());
    bool anyForward = false, anyDecorated = false;
    for (const auto& row : rows) {
        shown.push_back(show(ctx.names, row.name));
        anyForward = anyForward || !row.forward.empty();
        anyDecorated = anyDecorated || !shown.back().decorated.empty();
    }
    block.table.head = {w.t(L"Ordinal"), w.t(L"RVA"), w.t(L"Name")};
    block.table.right = {true, true, false};
    if (anyDecorated) block.table.head.push_back(w.t(L"Decorated"));
    if (anyForward) block.table.head.push_back(w.t(L"Forwarded to"));
    block.table.rows.reserve(rows.size());
    for (size_t i = 0; i < rows.size(); ++i) {
        std::vector<std::wstring> cells{std::to_wstring(rows[i].ordinal), rows[i].forward.empty() ? hex(rows[i].rva, 8) : L"", shown[i].name};
        if (anyDecorated) cells.push_back(shown[i].decorated);
        if (anyForward) cells.push_back(ansi(rows[i].forward, 256));
        block.table.rows.push_back(std::move(cells));
    }
    block.table.omitted = static_cast<size_t>(exported - rows.size());
    if (block.table.omitted) ctx.partial = true;
    return block;
}
}
