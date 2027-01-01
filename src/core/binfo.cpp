#include "binary_info.h"
#include "binfo_eot.h"
#include "binfo_pe.h"

// Recognises a PE image or an Embedded OpenType font by its content and describes it; nothing else is recognised.
namespace eve::binfo {
std::optional<Report> inspect(const IByteStream& stream, uint64_t size, Bytes head, const Language& language) noexcept {
    try {
        if (auto report = detail::inspectPe(stream, size, head, language)) return report;
        return detail::inspectEot(stream, size, head, language);
    } catch (...) {
        return std::nullopt;
    }
}
}
