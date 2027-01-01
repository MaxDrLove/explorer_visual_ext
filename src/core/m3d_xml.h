#pragma once
#include "m3d.h"
#include <charconv>

// Minimal non-recursive XML pull tokenizer over a UTF-8 text: elements, attributes and raw text, enough for AMF,
// Collada and X3D. It never resolves external entities and does not check that end tags match.
#if ENABLE_EXTRA_3D
namespace eve::m3d {
// One number / one non-negative integer from element text; they throw wil::ResultException when malformed.
inline float xmlNumber(std::string_view text) {
    float v = 0;
    text = trim(text);
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, !nextNumber(text, v));
    return v;
}
inline UINT xmlIndex(std::string_view text) {
    text = trim(text);
    UINT v = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, ec != std::errc{} || end != text.data() + text.size());
    return v;
}
struct XmlAttr {
    std::string_view name, value;       // local name (prefix removed); the value still holds entity references
};

class XmlPull {
public:
    enum class Kind { start, end, text, done };
    static constexpr size_t maxDepth = 100'000, maxAttributes = 256;

    explicit XmlPull(std::string_view source) : src_(source) {
        if (src_.starts_with("\xEF\xBB\xBF")) pos_ = 3;
    }
    // `name` and `attrs` describe the element of a start or end event; `text` holds the raw characters of a text event.
    std::string_view name, text;
    std::vector<XmlAttr> attrs;
    size_t depth = 0;                   // open elements: 1 inside the root, 0 after it closes

    Kind next() {
        if (pendingEnd_) {
            pendingEnd_ = false;
            --depth;
            return Kind::end;
        }
        for (;;) {
            if (pos_ >= src_.size()) return Kind::done;
            if (src_[pos_] != '<') {
                const auto stop = std::min(src_.find('<', pos_), src_.size());
                text = src_.substr(pos_, stop - pos_);
                pos_ = stop;
                if (!blank(text)) return Kind::text;
                continue;
            }
            if (src_.compare(pos_, 4, "<!--") == 0) { pos_ = after("-->", pos_ + 4); continue; }
            if (src_.compare(pos_, 9, "<![CDATA[") == 0) {
                const auto stop = std::min(src_.find("]]>", pos_ + 9), src_.size());
                text = src_.substr(pos_ + 9, stop - pos_ - 9);
                pos_ = std::min(stop + 3, src_.size());
                return Kind::text;
            }
            if (pos_ + 1 >= src_.size()) return Kind::done;
            const char c = src_[pos_ + 1];
            if (c == '?') { pos_ = after("?>", pos_ + 2); continue; }
            if (c == '!') { skipDeclaration(); continue; }
            if (c == '/') {
                const auto stop = std::min(src_.find('>', pos_), src_.size());
                name = local(trimName(src_.substr(pos_ + 2, stop - pos_ - 2)));
                pos_ = std::min(stop + 1, src_.size());
                attrs.clear();
                if (depth == 0) continue;
                --depth;
                return Kind::end;
            }
            return start();
        }
    }
    // After a start event, with `own` = depth right after it: advances to the next child element (depth own + 1) and
    // returns true, or returns false once the element itself has ended. Children must be consumed before the next call.
    bool child(size_t own) {
        for (;;) {
            const auto kind = next();
            if (kind == Kind::done) return false;
            if (kind == Kind::start) return true;
            if (kind == Kind::end && depth < own) return false;
        }
    }
    // After a start event: consumes everything up to and including the matching end event.
    void skip() {
        const size_t target = depth - 1;
        while (depth > target) {
            if (next() == Kind::done) return;
        }
    }
    // After a start event: the element's own text (first run only), consuming the matching end event.
    std::string_view content() {
        const size_t target = depth - 1;
        std::string_view result;
        bool got = false;
        while (depth > target) {
            const auto kind = next();
            if (kind == Kind::done) break;
            if (kind == Kind::text && !got) { result = text; got = true; }
            else if (kind == Kind::start) skip();
        }
        return result;
    }
    [[nodiscard]] std::string_view attr(std::string_view key) const {
        for (const auto& a : attrs) if (a.name == key) return a.value;
        return {};
    }
    [[nodiscard]] bool has(std::string_view key) const {
        return std::ranges::any_of(attrs, [&](const XmlAttr& a) { return a.name == key; });
    }

    // &lt; &gt; &amp; &quot; &apos; and numeric references; anything else stays as written.
    static std::string decode(std::string_view raw) {
        std::string out;
        out.reserve(raw.size());
        for (size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] != '&') { out += raw[i]; continue; }
            const auto semi = raw.find(';', i);
            if (semi == std::string_view::npos || semi - i > 10) { out += raw[i]; continue; }
            const auto entity = raw.substr(i + 1, semi - i - 1);
            char32_t cp = 0;
            if (entity == "lt") cp = '<';
            else if (entity == "gt") cp = '>';
            else if (entity == "amp") cp = '&';
            else if (entity == "quot") cp = '"';
            else if (entity == "apos") cp = '\'';
            else if (entity.size() > 1 && entity[0] == '#') {
                const bool hex = entity[1] == 'x' || entity[1] == 'X';
                uint32_t v = 0;
                const auto digits = entity.substr(hex ? 2 : 1);
                const auto [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), v, hex ? 16 : 10);
                if (ec == std::errc{} && end == digits.data() + digits.size() && v > 0 && v < 0x110000) cp = v;
            }
            if (!cp) { out += raw[i]; continue; }
            if (cp < 0x80) out += static_cast<char>(cp);
            else if (cp < 0x800) { out += static_cast<char>(0xc0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3f)); }
            else if (cp < 0x10000) {
                out += static_cast<char>(0xe0 | (cp >> 12)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
                out += static_cast<char>(0x80 | (cp & 0x3f));
            } else {
                out += static_cast<char>(0xf0 | (cp >> 18)); out += static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
                out += static_cast<char>(0x80 | ((cp >> 6) & 0x3f)); out += static_cast<char>(0x80 | (cp & 0x3f));
            }
            i = semi;
        }
        return out;
    }

private:
    std::string_view src_;
    size_t pos_ = 0;
    bool pendingEnd_ = false;

    static bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
    static bool blank(std::string_view s) { return std::ranges::all_of(s, space); }
    static std::string_view trimName(std::string_view s) {
        while (!s.empty() && space(s.back())) s.remove_suffix(1);
        return s;
    }
    static std::string_view local(std::string_view qualified) {
        const auto colon = qualified.rfind(':');
        return colon == std::string_view::npos ? qualified : qualified.substr(colon + 1);
    }
    size_t after(std::string_view marker, size_t from) const {
        const auto at = src_.find(marker, from);
        return at == std::string_view::npos ? src_.size() : at + marker.size();
    }
    void skipDeclaration() {    // <!DOCTYPE ...> with an optional [internal subset]
        size_t nest = 0;
        char quote = 0;
        for (size_t i = pos_ + 2; i < src_.size(); ++i) {
            const char c = src_[i];
            if (quote) { if (c == quote) quote = 0; continue; }
            if (c == '"' || c == '\'') quote = c;
            else if (c == '[') ++nest;
            else if (c == ']' && nest) --nest;
            else if (c == '>' && !nest) { pos_ = i + 1; return; }
        }
        pos_ = src_.size();
    }
    Kind start() {
        size_t i = pos_ + 1;
        const size_t nameStart = i;
        while (i < src_.size() && !space(src_[i]) && src_[i] != '/' && src_[i] != '>') ++i;
        name = local(src_.substr(nameStart, i - nameStart));
        attrs.clear();
        bool empty = false;
        for (;;) {
            while (i < src_.size() && space(src_[i])) ++i;
            THROW_HR_IF(WINCODEC_ERR_BADIMAGE, i >= src_.size());
            if (src_[i] == '>') { ++i; break; }
            if (src_[i] == '/') {
                ++i;
                if (i < src_.size() && src_[i] == '>') { empty = true; ++i; break; }
                continue;
            }
            const size_t keyStart = i;
            while (i < src_.size() && !space(src_[i]) && src_[i] != '=' && src_[i] != '>' && src_[i] != '/') ++i;
            const auto key = src_.substr(keyStart, i - keyStart);
            while (i < src_.size() && space(src_[i])) ++i;
            std::string_view value;
            if (i < src_.size() && src_[i] == '=') {
                ++i;
                while (i < src_.size() && space(src_[i])) ++i;
                THROW_HR_IF(WINCODEC_ERR_BADIMAGE, i >= src_.size());
                if (src_[i] == '"' || src_[i] == '\'') {
                    const char quote = src_[i++];
                    const auto stop = src_.find(quote, i);
                    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, stop == std::string_view::npos);
                    value = src_.substr(i, stop - i);
                    i = stop + 1;
                } else {
                    const size_t valueStart = i;
                    while (i < src_.size() && !space(src_[i]) && src_[i] != '>') ++i;
                    value = src_.substr(valueStart, i - valueStart);
                }
            }
            if (!key.empty() && attrs.size() < maxAttributes) attrs.push_back({local(key), value});
        }
        pos_ = i;
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, depth >= maxDepth);
        ++depth;
        pendingEnd_ = empty;
        text = {};
        return Kind::start;
    }
};
}
#endif
