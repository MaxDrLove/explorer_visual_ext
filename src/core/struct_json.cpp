#include "struct_json.h"
#include <array>
#include <cstring>

namespace eve::structured::json {
namespace {
bool hex4(const char* p, const char* end, uint32_t& out) noexcept {
    if (end - p < 4) return false;
    out = 0;
    for (int i = 0; i < 4; ++i) {
        const char c = p[i];
        uint32_t d;
        if (c >= '0' && c <= '9') d = static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = static_cast<uint32_t>(c - 'A' + 10);
        else return false;
        out = out * 16 + d;
    }
    return true;
}
void utf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) {
        out += static_cast<char>(0xc0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xe0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
        out += static_cast<char>(0x80 | (cp & 0x3f));
    } else {
        out += static_cast<char>(0xf0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
        out += static_cast<char>(0x80 | (cp & 0x3f));
    }
}

// Returns the position after the closing quote, or nullptr for a bad escape or a missing quote.
const char* checkString(const char* p, const char* end) noexcept {
    ++p;
    while (p < end) {
        const char c = *p;
        if (c == '"') return p + 1;
        if (c != '\\') {
            ++p;
            continue;
        }
        if (++p >= end) return nullptr;
        switch (*p) {
        case '"': case '\\': case '/': case 'b': case 'f': case 'n': case 'r': case 't': ++p; break;
        case 'u': {
            uint32_t ignored;
            if (!hex4(p + 1, end, ignored)) return nullptr;
            p += 5;
            break;
        }
        default: return nullptr;
        }
    }
    return nullptr;
}
bool digits(const char*& p, const char* end) noexcept {
    const char* start = p;
    while (p < end && *p >= '0' && *p <= '9') ++p;
    return p != start;
}
// Numbers (strict) and the literals true, false, null, plus the NaN/Infinity that Python emits.
const char* checkScalar(const char* p, const char* end) noexcept {
    const auto literal = [&](std::string_view word) -> const char* {
        if (static_cast<size_t>(end - p) < word.size() || std::memcmp(p, word.data(), word.size()) != 0) return nullptr;
        return p + word.size();
    };
    switch (*p) {
    case 't': return literal("true");
    case 'f': return literal("false");
    case 'n': return literal("null");
    case 'N': return literal("NaN");
    case 'I': return literal("Infinity");
    default: break;
    }
    if (*p == '-') {
        if (p + 1 < end && p[1] == 'I') {
            ++p;
            return literal("Infinity");
        }
        ++p;
    }
    if (p >= end) return nullptr;
    if (*p == '0') ++p;
    else if (!digits(p, end)) return nullptr;
    if (p < end && *p == '.') {
        ++p;
        if (!digits(p, end)) return nullptr;
    }
    if (p < end && (*p == 'e' || *p == 'E')) {
        ++p;
        if (p < end && (*p == '+' || *p == '-')) ++p;
        if (!digits(p, end)) return nullptr;
    }
    return p;
}
}

std::string unescape(std::string_view raw, size_t limit) {
    std::string out;
    out.reserve(std::min(raw.size(), limit == std::string::npos ? raw.size() : limit));
    const char* p = raw.data();
    const char* const end = p + raw.size();
    while (p < end && out.size() < limit) {
        const char* run = p;
        while (p < end && *p != '\\') ++p;
        out.append(run, static_cast<size_t>(p - run));
        if (p >= end) break;
        if (++p >= end) break;
        switch (*p++) {
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u': {
            uint32_t cp{};
            if (!hex4(p, end, cp)) {
                utf8(out, 0xfffd);
                break;
            }
            p += 4;
            if (cp >= 0xd800 && cp < 0xdc00) {
                uint32_t low{};
                if (end - p >= 6 && p[0] == '\\' && p[1] == 'u' && hex4(p + 2, end, low) && low >= 0xdc00 && low < 0xe000) {
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                    p += 6;
                } else cp = 0xfffd;
            } else if (cp >= 0xdc00 && cp < 0xe000) cp = 0xfffd;
            utf8(out, cp);
            break;
        }
        default: out += p[-1]; break;   // \" \\ \/ and unknown escapes keep the character
        }
    }
    if (out.size() > limit) {
        out.resize(limit);
        // Do not leave half of a multi-byte character at the cut.
        while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xc0) == 0x80) out.pop_back();
        if (!out.empty() && static_cast<unsigned char>(out.back()) >= 0xc0) out.pop_back();
    }
    return out;
}

Status validate(std::string_view text, size_t maxDepth) {
    Status status;
    const char* const origin = text.data();
    const char* p = origin;
    const char* const end = p + text.size();
    if (end - p >= 3 && static_cast<unsigned char>(p[0]) == 0xef && static_cast<unsigned char>(p[1]) == 0xbb &&
        static_cast<unsigned char>(p[2]) == 0xbf)
        p += 3;
    p = detail::skipSpace(p, end);
    status.begin = static_cast<size_t>(p - origin);
    maxDepth = std::min<size_t>(maxDepth, 4096);

    enum class S : uint8_t { value, arrayFirst, arrayNext, objectFirst, objectKey, colon, objectNext, done };
    S state = S::value;
    std::string stack;   // 'a' or 'o' per open container
    stack.reserve(std::min<size_t>(maxDepth, 256) + 1);
    const auto finish = [&] {
        state = stack.empty() ? S::done : (stack.back() == 'a' ? S::arrayNext : S::objectNext);
    };
    const auto open = [&](char kind, S next) {
        if (stack.size() >= maxDepth) {
            status.tooDeep = true;
            return false;
        }
        stack.push_back(kind);
        status.depth = std::max(status.depth, stack.size());
        state = next;
        return true;
    };
    for (;;) {
        p = detail::skipSpace(p, end);
        if (state == S::done) {
            status.valid = p == end;
            return status;
        }
        if (p >= end) return status;
        const char c = *p;
        switch (state) {
        case S::value:
            if (c == '{') {
                if (!open('o', S::objectFirst)) return status;
                ++p;
            } else if (c == '[') {
                if (!open('a', S::arrayFirst)) return status;
                ++p;
            } else if (c == '"') {
                p = checkString(p, end);
                if (!p) return status;
                finish();
            } else {
                p = checkScalar(p, end);
                if (!p) return status;
                finish();
            }
            break;
        case S::arrayFirst:
            if (c == ']') {
                ++p;
                stack.pop_back();
                finish();
            } else state = S::value;
            break;
        case S::arrayNext:
            if (c == ',') {
                ++p;
                state = S::value;
            } else if (c == ']') {
                ++p;
                stack.pop_back();
                finish();
            } else return status;
            break;
        case S::objectFirst:
            if (c == '}') {
                ++p;
                stack.pop_back();
                finish();
            } else if (c == '"') {
                p = checkString(p, end);
                if (!p) return status;
                state = S::colon;
            } else return status;
            break;
        case S::objectKey:
            if (c != '"') return status;
            p = checkString(p, end);
            if (!p) return status;
            state = S::colon;
            break;
        case S::colon:
            if (c != ':') return status;
            ++p;
            state = S::value;
            break;
        case S::objectNext:
            if (c == ',') {
                ++p;
                state = S::objectKey;
            } else if (c == '}') {
                ++p;
                stack.pop_back();
                finish();
            } else return status;
            break;
        case S::done: break;
        }
    }
}
}
