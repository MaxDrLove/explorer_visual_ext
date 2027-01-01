#include "binary_info.h"

// Placeholder until the PE and Embedded OpenType inspectors replace it: no content is recognised yet.
namespace eve::binfo {
std::optional<Report> inspect(const IByteStream&, uint64_t, Bytes, const Language&) noexcept { return std::nullopt; }
}
