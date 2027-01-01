#pragma once
#include "struct_common.h"
#include <span>

// A small pull-free XML scanner for files that may be hundreds of megabytes (GPX, KML): the bytes come from the
// document in 1 MiB chunks and nothing of the text is kept, so memory stays flat and a hostile file can neither
// blow it up nor stall the host. It is deliberately forgiving: broken markup is skipped, not fatal, DOCTYPEs are
// ignored (no entity is ever expanded, only the five predefined ones and numeric references) and nothing recurses.
// UTF-8, UTF-16 (BOM or "<" pattern) and the single-byte code pages named by the XML declaration are decoded.
namespace eve::structured::xml {
struct Attribute {
    std::string_view name, value;   // as written (entities not decoded); valid only during the callback
};

class Sink {
public:
    virtual ~Sink() = default;
    // Start tag (a self-closing element is followed at once by close()). Returning false stops the scan.
    virtual bool open(std::string_view name, std::span<const Attribute> attributes) = 0;
    // Character data and CDATA, entities decoded, in pieces of at most about 1 MiB.
    virtual void text(std::string_view chunk) = 0;
    virtual void close(std::string_view name) = 0;
    // Returning false lets the scanner skip the text of the current element without decoding it.
    [[nodiscard]] virtual bool wantsText() const { return true; }
};

enum class End : uint8_t {
    complete,     // the whole document was read
    stopped,      // the sink asked to stop
    truncated,    // the byte or time limit was reached
    tooDeep,      // elements nested deeper than the limit
    unreadable,   // the stream failed
};
struct Limits {
    uint64_t bytes = 256 * MiB;
    size_t depth = 256;
    double seconds = 12;
};
struct Outcome {
    End end{};
    uint64_t consumed{};   // bytes requested from the stream
};
[[nodiscard]] Outcome scan(const IByteStream& stream, Sink& sink, const Limits& limits = {});

// "gx:coord" -> "coord"
[[nodiscard]] inline std::string_view localName(std::string_view qualified) noexcept {
    const auto colon = qualified.rfind(':');
    return colon == qualified.npos ? qualified : qualified.substr(colon + 1);
}
}
