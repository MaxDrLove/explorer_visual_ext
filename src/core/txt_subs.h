#pragma once
#include "txt_page.h"

// Timed-cue view of subtitles (.srt .vtt .ass .ssa .sub) and lyrics (.lrc).
namespace eve::txt {
enum class SubFormat : uint8_t { srt, vtt, ass, ssa, microdvd, mpl2, subviewer, lrc };

struct Cue {
    double start{}, end{};   // seconds
    uint32_t number{};
    std::wstring text;       // styling removed, lines separated by '\n'
};
struct Subs {
    SubFormat format{};
    std::vector<Cue> cues;
    double duration{};       // end of the last cue (last timestamp for lyrics)
    bool ranges{};           // false for lyrics, whose lines only have a start time
    std::wstring title, artist, album, author, resolution;
};

// True when `text` (the start of a .sub file) is a text subtitle format, not VobSub or anything else.
[[nodiscard]] bool looksLikeSubtitles(View text);
// Parsed cues of the model, or null when the extension is not a subtitle one or no cue could be read.
[[nodiscard]] std::shared_ptr<const Subs> subsOf(const Model& model);
[[nodiscard]] Result<PreviewPage> subsPage(const Document& doc, const Model& model, const Subs& subs, UINT side,
                                           size_t first, bool preview);
// "742 cues | 1:32:10"
[[nodiscard]] std::wstring subsSummary(const Document& doc, const Subs& subs);
void subsDetails(const Document& doc, const Subs& subs, Properties& properties);
}
