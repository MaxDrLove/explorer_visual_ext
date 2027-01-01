#include "asset_font.h"
#include "asset_text.h"
#include "graphics.h"
#include "tools.h"

namespace eve::asset {
namespace {
constexpr uint32_t woffSignature = tag('w', 'O', 'F', 'F'), woff2Signature = tag('w', 'O', 'F', '2');
constexpr uint32_t flavorTrueType = 0x00010000, flavorTrue = tag('t', 'r', 'u', 'e'), flavorCff = tag('O', 'T', 'T', 'O'),
                   flavorCollection = tag('t', 't', 'c', 'f');
constexpr size_t woffHeader = 44, woffEntry = 20, sfntHeader = 12, sfntEntry = 16;

void store(Buffer& out, size_t at, uint32_t value, size_t count) {
    for (size_t j = 0; j < count; ++j)
        out.at(at + j) = static_cast<std::byte>((value >> (8 * (count - 1 - j))) & 0xff);
}
uint64_t pad4(uint64_t n) noexcept { return (n + 3) & ~uint64_t(3); }
bool knownFlavor(uint32_t flavor) noexcept {
    return flavor == flavorTrueType || flavor == flavorTrue || flavor == flavorCff;
}

struct Block {
    uint32_t tag, offset, compressed, original, checksum;
};
}

bool hasWebFontSignature(Bytes data) noexcept {
    const uint32_t magic = peek(data, 0, 4);
    return magic == woffSignature || magic == woff2Signature;
}

Result<Unpacked> unpackWoff(Bytes file) try {
    if (file.size() < woffHeader || peek(file, 0, 4) != woffSignature) return fail("Not a WOFF font");
    Unpacked out;
    out.flavor = peek(file, 4, 4);
    if (out.flavor == flavorCollection)
        return fail("Font collections are not supported in WOFF", WINCODEC_ERR_UNSUPPORTEDOPERATION);
    if (!knownFlavor(out.flavor)) return fail("Unsupported font flavor", WINCODEC_ERR_UNSUPPORTEDOPERATION);
    const uint32_t declaredLength = peek(file, 8, 4), count = peek(file, 12, 2), declaredSfnt = peek(file, 16, 4);
    if (declaredLength > file.size() || declaredLength < woffHeader) return fail("Truncated WOFF font");
    const Bytes whole = file.first(declaredLength);
    if (!count || count > maxTables) return fail("Invalid WOFF table count", E_INVALIDARG);
    const size_t directoryEnd = woffHeader + woffEntry * size_t(count);
    if (directoryEnd > whole.size()) return fail("Truncated WOFF table directory");
    out.major = static_cast<uint16_t>(peek(whole, 20, 2));
    out.minor = static_cast<uint16_t>(peek(whole, 22, 2));

    std::vector<Block> blocks(count);
    uint64_t total = sfntHeader + uint64_t(sfntEntry) * count;
    for (size_t i = 0; i < count; ++i) {
        const size_t at = woffHeader + woffEntry * i;
        blocks[i] = {peek(whole, at, 4), peek(whole, at + 4, 4), peek(whole, at + 8, 4), peek(whole, at + 12, 4),
                     peek(whole, at + 16, 4)};
        const auto& b = blocks[i];
        if (b.original > fontLimit || b.compressed > b.original || (!b.compressed && b.original))
            return fail("Invalid WOFF table size", E_INVALIDARG);
        if (b.compressed && (b.offset < directoryEnd || uint64_t(b.offset) + b.compressed > whole.size()))
            return fail("WOFF table lies outside the file");
        total += pad4(b.original);
        if (total > fontLimit) return fail("Font exceeds the size limit", E_INVALIDARG);
    }
    // The header may over-report the size but never under-report what the directory needs (padding aside).
    if (total > uint64_t(declaredSfnt) + 3) return fail("WOFF sizes are inconsistent", E_INVALIDARG);

    std::vector<size_t> order(count);
    for (size_t i = 0; i < count; ++i) order[i] = i;
    std::ranges::sort(order, {}, [&](size_t i) { return blocks[i].offset; });
    uint64_t end = directoryEnd;
    for (const size_t i : order) {
        if (!blocks[i].compressed) continue;
        if (blocks[i].offset < end) return fail("WOFF tables overlap");
        end = uint64_t(blocks[i].offset) + blocks[i].compressed;
    }
    std::ranges::sort(order, {}, [&](size_t i) { return blocks[i].tag; });
    for (size_t k = 1; k < count; ++k)
        if (blocks[order[k]].tag == blocks[order[k - 1]].tag) return fail("Duplicate WOFF table");

    out.sfnt.assign(static_cast<size_t>(total), std::byte{});
    unsigned power = 0;
    while ((2u << power) <= count) ++power;
    const uint32_t searchRange = (1u << power) * 16;
    store(out.sfnt, 0, out.flavor, 4);
    store(out.sfnt, 4, count, 2);
    store(out.sfnt, 6, searchRange, 2);
    store(out.sfnt, 8, power, 2);
    store(out.sfnt, 10, count * 16 - searchRange, 2);
    uint64_t offset = sfntHeader + uint64_t(sfntEntry) * count;
    for (size_t k = 0; k < count; ++k) {
        const auto& b = blocks[order[k]];
        const size_t entry = sfntHeader + sfntEntry * k;
        store(out.sfnt, entry, b.tag, 4);
        store(out.sfnt, entry + 4, b.checksum, 4);
        store(out.sfnt, entry + 8, static_cast<uint32_t>(offset), 4);
        store(out.sfnt, entry + 12, b.original, 4);
        if (b.original) {
            const Bytes packed = whole.subspan(b.offset, b.compressed);
            auto* target = out.sfnt.data() + offset;
            if (b.compressed == b.original) {
                std::copy(packed.begin(), packed.end(), target);
            } else {
                auto table = inflateZlib(packed, b.original);
                if (!table) return std::unexpected(table.error());
                if (table->size() != b.original) return fail("WOFF table has the wrong decompressed size");
                std::copy(table->begin(), table->end(), target);
            }
        }
        offset += pad4(b.original);
    }

    const uint32_t metaOffset = peek(whole, 24, 4), metaLength = peek(whole, 28, 4), metaOriginal = peek(whole, 32, 4);
    if (metaLength && metaOriginal && metaOriginal <= metaLimit && metaOffset >= directoryEnd &&
        uint64_t(metaOffset) + metaLength <= whole.size()) {
        if (auto xml = inflateZlib(whole.subspan(metaOffset, metaLength), metaOriginal)) out.metadata = std::move(*xml);
    }
    return out;
} catch (const wil::ResultException& e) {
    return fail("Cannot unpack the WOFF font", e.GetErrorCode());
} catch (const std::bad_alloc&) {
    return fail("Out of memory while decompressing", E_OUTOFMEMORY);
}

namespace {
struct NameRecord {
    uint16_t platform{}, encoding{}, language{}, id{};
    Bytes text;
};
std::wstring decodeRecord(const NameRecord& r) {
    if (r.platform == 0 || r.platform == 3 || (r.platform == 2 && r.encoding == 1)) {
        std::wstring s;
        for (size_t i = 0; i + 1 < r.text.size(); i += 2) s += static_cast<wchar_t>(peek(r.text, i, 2));
        return s;
    }
    // Macintosh Roman is the only legacy encoding worth decoding; other scripts are skipped in favour of Unicode.
    const bool roman = r.platform == 1 && r.encoding == 0;
    if (r.text.empty() || (!roman && r.platform != 2)) return {};
    const UINT page = roman ? 10000 : 1252;
    const int n = MultiByteToWideChar(page, 0, reinterpret_cast<const char*>(r.text.data()),
                                      static_cast<int>(r.text.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring s(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(page, 0, reinterpret_cast<const char*>(r.text.data()), static_cast<int>(r.text.size()),
                        s.data(), n);
    return s;
}
int preference(const NameRecord& r) noexcept {
    if (r.platform == 3) return r.language == 0x0409 ? 100 : (r.language & 0x3ff) == 9 ? 90 : 50;
    if (r.platform == 1) return r.language == 0 ? 80 : 40;
    if (r.platform == 0) return 70;
    return 10;
}
std::wstring pick(std::span<const NameRecord> records, std::initializer_list<uint16_t> ids) {
    for (const uint16_t id : ids) {
        const NameRecord* best = nullptr;
        std::wstring text;
        for (const auto& r : records) {
            if (r.id != id || (best && preference(r) <= preference(*best))) continue;
            auto decoded = clean(decodeRecord(r));
            if (decoded.empty()) continue;
            best = &r;
            text = std::move(decoded);
        }
        if (best) return text;
    }
    return {};
}
}

FontInfo readFontInfo(Bytes sfnt) noexcept try {
    FontInfo info;
    size_t base = 0;
    if (peek(sfnt, 0, 4) == flavorCollection) {
        info.fonts = std::max<uint32_t>(1, std::min<uint32_t>(peek(sfnt, 8, 4), 65535));
        base = peek(sfnt, 12, 4);
    }
    if (base > sfnt.size() || !knownFlavor(peek(sfnt, base, 4))) return info;
    info.cff = peek(sfnt, base, 4) == flavorCff;
    const uint32_t count = peek(sfnt, base + 4, 2);
    if (!count || count > maxTables) return info;
    struct Table {
        uint32_t tag;
        Bytes data;
    };
    std::vector<Table> tables;
    for (size_t i = 0; i < count; ++i) {
        const size_t at = base + sfntHeader + sfntEntry * i;
        if (at + sfntEntry > sfnt.size()) break;
        const uint32_t offset = peek(sfnt, at + 8, 4), length = peek(sfnt, at + 12, 4);
        if (offset <= sfnt.size() && length <= sfnt.size() - offset)
            tables.push_back({peek(sfnt, at, 4), sfnt.subspan(offset, length)});
    }
    const auto find = [&](uint32_t wanted) -> Bytes {
        for (const auto& t : tables) if (t.tag == wanted) return t.data;
        return {};
    };
    info.valid = true;
    for (const auto& t : tables) {
        if (t.tag == tag('C', 'F', 'F', ' ') || t.tag == tag('C', 'F', 'F', '2')) info.cff = true;
        else if (t.tag == tag('g', 'l', 'y', 'f')) info.cff = false;
    }
    const Bytes head = find(tag('h', 'e', 'a', 'd'));
    const Bytes maxp = find(tag('m', 'a', 'x', 'p'));
    const Bytes name = find(tag('n', 'a', 'm', 'e'));
    info.unitsPerEm = peek(head, 18, 2);
    info.glyphs = peek(maxp, 4, 2);

    std::vector<NameRecord> records;
    const uint32_t recordCount = std::min<uint32_t>(peek(name, 2, 2), 4096), stringOffset = peek(name, 4, 2);
    for (size_t i = 0; i < recordCount; ++i) {
        const size_t at = 6 + 12 * i;
        if (at + 12 > name.size()) break;
        const uint32_t length = peek(name, at + 8, 2), offset = peek(name, at + 10, 2);
        if (size_t(stringOffset) + offset > name.size() || length > name.size() - stringOffset - offset) continue;
        // Only the start of long strings (license texts) is ever displayed.
        records.push_back({static_cast<uint16_t>(peek(name, at, 2)), static_cast<uint16_t>(peek(name, at + 2, 2)),
                           static_cast<uint16_t>(peek(name, at + 4, 2)), static_cast<uint16_t>(peek(name, at + 6, 2)),
                           name.subspan(stringOffset + offset, std::min<size_t>(length, 1024))});
    }
    auto& n = info.names;
    n.family = pick(records, {16, 1});
    n.style = pick(records, {17, 2});
    n.fullName = pick(records, {4});
    n.version = pick(records, {5});
    n.postscript = pick(records, {6});
    n.copyright = pick(records, {0});
    n.trademark = pick(records, {7});
    n.manufacturer = pick(records, {8});
    n.designer = pick(records, {9});
    n.description = pick(records, {10});
    n.vendorUrl = pick(records, {11});
    n.designerUrl = pick(records, {12});
    n.license = pick(records, {13});
    n.licenseUrl = pick(records, {14});
    if (n.version.empty() && head.size() >= 8) {
        // head.fontRevision is a 16.16 fixed-point number.
        const auto revision = static_cast<double>(peek(head, 4, 4)) / 65536.0;
        n.version = std::format(L"{:.3f}", revision);
    }
    return info;
} catch (...) {
    return {};
}

namespace {
struct Candidate {
    std::wstring text;
    int score = -1;
};
int languageScore(std::wstring_view lang, std::wstring_view preferred) noexcept {
    if (lang.empty()) return 2;
    const auto primary = [](std::wstring_view tag) { return tag.substr(0, tag.find_first_of(L"-_")); };
    const auto equals = [](std::wstring_view a, std::wstring_view b) {
        return a.size() == b.size() && std::ranges::equal(a, b, [](wchar_t x, wchar_t y) {
            return (x | 0x20) == (y | 0x20);
        });
    };
    if (equals(primary(lang), primary(preferred))) return 4;
    if (equals(primary(lang), L"en")) return 3;
    return 1;
}
std::wstring attribute(IXmlReader& xml, std::wstring_view wanted) {
    std::wstring value;
    if (xml.MoveToFirstAttribute() != S_OK) return value;
    do {
        const WCHAR* local = nullptr;
        if (SUCCEEDED(xml.GetLocalName(&local, nullptr)) && local && wanted == local) {
            const WCHAR* text = nullptr;
            if (SUCCEEDED(xml.GetValue(&text, nullptr)) && text) value = text;
            break;
        }
    } while (xml.MoveToNextAttribute() == S_OK);
    xml.MoveToElement();
    return value;
}
}

WebMeta readWebMeta(Bytes xmlBytes, std::wstring_view language) noexcept try {
    WebMeta meta;
    if (xmlBytes.empty() || xmlBytes.size() > metaLimit) return meta;
    auto xml = xmlReader(xmlBytes);
    std::vector<std::wstring> path;
    std::wstring text, textLanguage;
    Candidate description, license, copyright, trademark;
    size_t credits = 0;
    XmlNodeType type;
    const auto parent = [&](size_t up) -> std::wstring_view {
        return path.size() > up ? std::wstring_view(path[path.size() - 1 - up]) : std::wstring_view();
    };
    const auto inText = [&] { return std::ranges::find(path, L"text") != path.end(); };
    while (xml->Read(&type) == S_OK) {
        if (type == XmlNodeType_Element) {
            const WCHAR* local = nullptr;
            if (FAILED(xml->GetLocalName(&local, nullptr)) || !local) break;
            const std::wstring name = local;
            const bool empty = xml->IsEmptyElement();
            if (path.size() < 16) {
                if (name == L"vendor" && path.size() == 1) {
                    meta.vendor = clean(attribute(*xml, L"name"));
                    meta.vendorUrl = clean(attribute(*xml, L"url"));
                } else if (name == L"licensee" && path.size() == 1) {
                    meta.licensee = clean(attribute(*xml, L"name"));
                } else if (name == L"license" && path.size() == 1) {
                    meta.licenseUrl = clean(attribute(*xml, L"url"));
                } else if (name == L"credit" && parent(0) == L"credits" && credits < 16) {
                    auto who = clean(attribute(*xml, L"name"), 80);
                    const auto role = clean(attribute(*xml, L"role"), 60);
                    if (!who.empty()) {
                        if (!role.empty()) who += L" (" + role + L")";
                        meta.credits += (meta.credits.empty() ? L"" : L", ") + who;
                        ++credits;
                    }
                } else if (name == L"text") {
                    textLanguage = attribute(*xml, L"lang");
                    text.clear();
                }
            }
            if (!empty) path.push_back(name);
        } else if (type == XmlNodeType_Text || type == XmlNodeType_CDATA) {
            if (inText() && text.size() < 4000) {
                const WCHAR* value = nullptr;
                if (SUCCEEDED(xml->GetValue(&value, nullptr)) && value) text += value;
            }
        } else if (type == XmlNodeType_EndElement && !path.empty()) {
            if (path.back() == L"text" && path.size() >= 2 && path.size() <= 16) {
                const auto owner = std::wstring_view(path[path.size() - 2]);
                Candidate* slot = owner == L"description" ? &description : owner == L"license" ? &license :
                                  owner == L"copyright" ? &copyright : owner == L"trademark" ? &trademark : nullptr;
                const int score = languageScore(textLanguage, language);
                if (slot && score > slot->score) {
                    auto value = clean(text, 400);
                    if (!value.empty()) *slot = {std::move(value), score};
                }
                text.clear();
            }
            path.pop_back();
        }
    }
    meta.description = std::move(description.text);
    meta.license = std::move(license.text);
    meta.copyright = std::move(copyright.text);
    meta.trademark = std::move(trademark.text);
    return meta;
} catch (...) {
    return {};
}

Result<WebFont> loadWebFont(Bytes file, std::wstring_view language) try {
    const uint32_t magic = peek(file, 0, 4);
    if (magic != woffSignature && magic != woff2Signature) return fail("Not a WOFF or WOFF2 font");
    auto unpacked = magic == woffSignature ? unpackWoff(file) : unpackWoff2(file);
    if (!unpacked) return std::unexpected(unpacked.error());
    WebFont font;
    font.kind = magic == woffSignature ? WebFont::Kind::woff : WebFont::Kind::woff2;
    font.flavor = unpacked->flavor;
    font.major = unpacked->major;
    font.minor = unpacked->minor;
    font.info = readFontInfo(unpacked->sfnt);
    font.meta = readWebMeta(unpacked->metadata, language);
    font.sfnt = std::make_shared<const Buffer>(std::move(unpacked->sfnt));
    return font;
} catch (const std::bad_alloc&) {
    return fail("Out of memory while loading the font", E_OUTOFMEMORY);
}
}
