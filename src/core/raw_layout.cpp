#include "raw_layout.h"
#include <numeric>

namespace eve::raw {
namespace {
constexpr UINT weakSide = 640;               // below this a preview is worth looking beyond the structure for a better one
constexpr uint64_t weakScanBytes = 8 * MiB;  // scan window when only small previews are known
constexpr size_t scanHits = 64;              // JPEG starts examined per scanned window

bool validate(Source& src, Candidate& c) {
    if (!c.rowBytes) return validateJpeg(src, c);
    const uint64_t total = src.size(), need = uint64_t(c.rowBytes) * c.height;
    return validImage(c.width, c.height) && c.longest() >= minPreviewSide && c.offset <= total && need <= total - c.offset;
}

bool known(const std::vector<Candidate>& list, uint64_t offset) {
    return std::ranges::any_of(list, [&](const Candidate& c) { return c.offset == offset && !c.rowBytes; });
}

void scan(Source& src, std::vector<Candidate>& good, bool whole) {
    const uint64_t total = src.size(), window = whole ? scanBytes : weakScanBytes;
    std::vector<std::pair<uint64_t, uint64_t>> ranges{{0, std::min(total, window)}};
    if (whole && total > window) ranges.emplace_back(std::max(window, total - window), total);
    size_t examined = 0;
    for (const auto& [from, to] : ranges)
        for (const auto at : findJpegStarts(src, from, to, scanHits)) {
            if (examined >= scanHits || good.size() >= maxCandidates) return;
            if (known(good, at)) continue;
            ++examined;
            Candidate c;
            c.offset = at;
            if (validateJpeg(src, c)) good.push_back(c);
        }
}

// A preview JPEG usually repeats the camera data (ISO, exposure, ...) in its own APP1 block.
void completeFromPreviews(Source& src, Layout& layout) {
    int tried = 0;
    for (const auto& c : layout.candidates) {
        if (c.rowBytes || !c.exifSize) continue;
        if (++tried > 3) break;
        const auto block = src.read(c.offset + c.exifAt, c.exifSize);
        if (!block) continue;
        Source memory{Bytes(*block)};
        Meta other;
        std::vector<Candidate> ignored;
        walkTiff(memory, 0, Start::tiff, other, ignored);
        layout.meta.fill(other);
    }
}
}

Layout analyze(Source& src, Bytes prefix) {
    Layout layout;
    layout.format = detect(prefix);
    if (layout.format == Format::none) return layout;
    std::vector<Candidate> found;
    walkContainer(layout.format, src, layout.meta, found);
    auto& good = layout.candidates;
    for (auto& c : found)
        if (validate(src, c)) good.push_back(c);
    UINT strongest = 0;
    for (const auto& c : good) strongest = std::max(strongest, c.longest());
    if (strongest < weakSide) scan(src, good, good.empty());
    std::ranges::stable_sort(good, [](const Candidate& a, const Candidate& b) {
        if (a.truncated != b.truncated) return !a.truncated;
        return a.area() > b.area();
    });
    completeFromPreviews(src, layout);
    return layout;
}

std::vector<size_t> tryOrder(const Layout& layout, UINT side) {
    const auto& list = layout.candidates;
    std::vector<size_t> order(list.size());
    std::iota(order.begin(), order.end(), size_t{0});
    const auto enough = [&](size_t i) { return list[i].longest() >= side; };
    std::ranges::stable_sort(order, [&](size_t a, size_t b) {
        if (list[a].truncated != list[b].truncated) return !list[a].truncated;
        if (enough(a) != enough(b)) return enough(a);
        return enough(a) ? list[a].longest() < list[b].longest() : list[a].longest() > list[b].longest();
    });
    return order;
}
}
