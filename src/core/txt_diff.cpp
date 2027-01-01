#include "txt_diff.h"

namespace eve::txt {
namespace {
constexpr size_t npos = View::npos;

bool digit(wchar_t c) noexcept { return c >= L'0' && c <= L'9'; }
bool hex(wchar_t c) noexcept { return digit(c) || ((c | 0x20) >= L'a' && (c | 0x20) <= L'f'); }

bool number(View s, size_t& pos, uint32_t& value) noexcept {
    size_t i = pos;
    uint64_t v = 0;
    while (i < s.size() && digit(s[i]) && i - pos < 9) v = v * 10 + static_cast<uint64_t>(s[i++] - L'0');
    if (i == pos) return false;
    value = static_cast<uint32_t>(v);
    pos = i;
    return true;
}
// "-12,3" or "+7" (the length defaults to 1).
bool extent(View s, size_t& pos, wchar_t sign, uint32_t& start, uint32_t& length) noexcept {
    if (pos >= s.size() || s[pos] != sign) return false;
    ++pos;
    if (!number(s, pos, start)) return false;
    length = 1;
    if (pos < s.size() && s[pos] == L',') {
        ++pos;
        if (!number(s, pos, length)) return false;
    }
    return true;
}

struct Head {
    uint32_t oldStart{}, oldLength{}, newStart{}, newLength{};
    uint8_t parents{};   // 1 for "@@ -a,b +c,d @@", more for the combined "@@@ -a,b -a,b +c,d @@@"
    size_t end{};        // end of the closing "@@"
};
bool head(View s, Head& h) noexcept {
    size_t at = 0;
    while (at < s.size() && s[at] == L'@') ++at;
    if (at < 2 || at > 6 || at >= s.size() || s[at] != L' ') return false;
    h.parents = static_cast<uint8_t>(at - 1);
    size_t pos = at;
    const auto skip = [&] { while (pos < s.size() && s[pos] == L' ') ++pos; };
    for (uint8_t p = 0; p < h.parents; ++p) {
        skip();
        uint32_t start{}, length{};
        if (!extent(s, pos, L'-', start, length)) return false;
        if (!p) { h.oldStart = start; h.oldLength = length; }
    }
    skip();
    if (!extent(s, pos, L'+', h.newStart, h.newLength)) return false;
    skip();
    if (s.substr(pos, at) != View(L"@@@@@@").substr(0, at)) return false;
    h.end = pos + at;
    return true;
}

bool mboxFrom(View line) noexcept {
    if (!line.starts_with(L"From ")) return false;
    const auto space = line.find(L' ', 5);
    const size_t length = (space == npos ? line.size() : space) - 5;
    return (length == 40 || length == 64) && std::ranges::all_of(line.substr(5, length), hex);
}

struct Named {
    std::wstring name, path;   // what the file row shows, and the path its language comes from
};
View bare(View path) noexcept {
    if (const auto tab = path.find(L'\t'); tab != npos) path = path.substr(0, tab);
    while (!path.empty() && path.back() == L' ') path.remove_suffix(1);
    if (path.size() >= 2 && path.front() == L'"' && path.back() == L'"') path = path.substr(1, path.size() - 2);
    return path;
}
View stripped(View path) noexcept {
    if (path.starts_with(L"a/") || path.starts_with(L"b/")) path.remove_prefix(2);
    return path;
}
// "diff --git a/x b/x" shows "x", a rename shows "old → new".
Named gitName(View rest) {
    Named named{std::wstring(rest), std::wstring(rest)};
    if (!rest.starts_with(L"a/")) return named;
    if (rest.size() % 2 == 1) {
        const size_t mid = rest.size() / 2;
        if (rest[mid] == L' ' && rest.substr(mid + 1, 2) == L"b/" && rest.substr(2, mid - 2) == rest.substr(mid + 3)) {
            named.name = named.path = std::wstring(rest.substr(2, mid - 2));
            return named;
        }
    }
    if (const auto at = rest.rfind(L" b/"); at != npos && at >= 2) {
        named.path = std::wstring(rest.substr(at + 3));
        named.name = std::wstring(rest.substr(2, at - 2)) + L" \u2192 " + named.path;
    }
    return named;
}
Named diffName(View line) {
    if (line.starts_with(L"diff --git ")) return gitName(line.substr(11));
    View rest = line.substr(5);
    if (rest.starts_with(L"--cc ")) rest.remove_prefix(5);
    else if (rest.starts_with(L"--combined ")) rest.remove_prefix(11);
    else if (const auto space = rest.find_last_of(L' '); space != npos) rest.remove_prefix(space + 1);
    return {std::wstring(rest), std::wstring(rest)};
}
// A plain unified diff has no "diff" line: the "--- old" and "+++ new" pair names the file.
Named pairName(View oldLine, View newLine) {
    const View from = bare(oldLine.substr(4)), to = bare(newLine.substr(4));
    const View pick = to.empty() || to == L"/dev/null" ? from : to;
    return {std::wstring(stripped(pick)), std::wstring(pick)};
}
std::string extensionOf(View path) {
    const auto slash = path.find_last_of(L"/\\");
    const auto dot = path.rfind(L'.');
    std::string extension = ".";
    if (dot == npos || (slash != npos && dot < slash)) return extension;
    for (size_t i = dot + 1; i < path.size() && extension.size() < 16; ++i) {
        const wchar_t c = path[i];
        if (c < 0x21 || c > 0x7e) break;
        extension += static_cast<char>(c >= L'A' && c <= L'Z' ? c + 32 : c);
    }
    return extension;
}

std::shared_ptr<const Diff> parse(const Model& m) {
    auto diff = std::make_shared<Diff>();
    auto& rows = diff->rows;
    auto& files = diff->files;
    const size_t n = m.lines.size();
    rows.assign(n, DiffRow{});

    bool preamble = true;    // mail headers and commit message before the first file
    bool opened = false;     // a file header was read and its first hunk has not started
    bool seen = false;       // the current file has a hunk
    bool payload = false;    // base85 data of a git binary patch
    bool trailer = false;    // mail signature after the patch
    bool inHunk = false;
    size_t binaries = 0;
    Head h;
    uint32_t oldLeft = 0, newLeft = 0, oldNo = 0, newNo = 0;

    const auto begin = [&](size_t at, Named named) {
        DiffFile file;
        file.row = static_cast<uint32_t>(at);
        file.name = std::move(named.name);
        file.grammar = &syntax::grammarFor(extensionOf(named.path));
        files.push_back(std::move(file));
        rows[at].kind = RowKind::file;
        preamble = payload = trailer = inHunk = seen = false;
        opened = true;
    };
    const auto tally = [&](const DiffRow& row) {
        if (row.kind == RowKind::added) { ++files.back().added; ++diff->additions; }
        else if (row.kind == RowKind::removed) { ++files.back().removed; ++diff->deletions; }
        diff->largest = std::max({diff->largest, row.oldNumber, row.newNumber});
    };

    for (size_t i = 0; i < n; ++i) {
        const View line = m.line(i);
        DiffRow& row = rows[i];

        if (inHunk) {
            bool taken = true;
            if (line.starts_with(L'\\')) {
                row.kind = RowKind::note;
            } else if (h.parents == 1) {
                // The counts of the hunk header say where the hunk ends; a blank line is a context line whose
                // leading space was stripped.
                const wchar_t c = line.empty() ? L' ' : line[0];
                row.marks = 1;
                if (c == L' ') {
                    row.kind = RowKind::context;
                    row.oldNumber = oldNo++;
                    row.newNumber = newNo++;
                    if (oldLeft) --oldLeft;
                    if (newLeft) --newLeft;
                } else if (c == L'-') {
                    row.kind = RowKind::removed;
                    row.oldNumber = oldNo++;
                    if (oldLeft) --oldLeft;
                } else if (c == L'+') {
                    row.kind = RowKind::added;
                    row.newNumber = newNo++;
                    if (newLeft) --newLeft;
                } else {
                    taken = false;
                }
                if (taken && !oldLeft && !newLeft) inHunk = false;
            } else {
                // Combined diff: one marker column per parent; only removed lines may follow the last result line.
                const size_t marks = h.parents;
                bool minus = false, plus = false, valid = line.size() >= marks;
                for (size_t k = 0; valid && k < marks; ++k) {
                    minus = minus || line[k] == L'-';
                    plus = plus || line[k] == L'+';
                    valid = line[k] == L' ' || line[k] == L'+' || line[k] == L'-';
                }
                if (!valid || (!minus && !newLeft)) {
                    taken = false;
                } else {
                    row.marks = static_cast<uint8_t>(marks);
                    row.kind = minus ? RowKind::removed : plus ? RowKind::added : RowKind::context;
                    if (!minus) {
                        row.newNumber = newNo++;
                        if (newLeft) --newLeft;
                    }
                }
            }
            if (taken) {
                tally(row);
                continue;
            }
            row = {};
            inHunk = false;
        }

        if (payload) {
            if (!line.starts_with(L"diff ") && !mboxFrom(line) && line != L"-- ") {
                row.kind = RowKind::meta;
                continue;
            }
            payload = false;
        }
        if (mboxFrom(line)) {
            preamble = true;
            opened = seen = trailer = false;
            row.kind = RowKind::mail;
            continue;
        }
        if (trailer) {
            if (!line.starts_with(L"diff ")) {
                row.kind = RowKind::trailer;
                continue;
            }
            trailer = false;
        }
        if (line.starts_with(L"diff ")) {
            begin(i, diffName(line));
            continue;
        }
        if (i + 1 < n && line.starts_with(L"--- ") && m.line(i + 1).starts_with(L"+++ ")) {
            if (!opened || seen) begin(i, pairName(line, m.line(i + 1)));
            else row.kind = RowKind::meta;
            continue;
        }
        if (i > 0 && line.starts_with(L"+++ ") && m.line(i - 1).starts_with(L"--- ") &&
            (rows[i - 1].kind == RowKind::file || rows[i - 1].kind == RowKind::meta)) {
            row.kind = RowKind::meta;
            continue;
        }
        if (i + 1 < n && line.starts_with(L"Index: ") && m.line(i + 1).starts_with(L"====")) {
            begin(i, {std::wstring(line.substr(7)), std::wstring(line.substr(7))});
            continue;
        }
        Head next;
        const bool opens = head(line, next);
        if (preamble && !opens) {
            row.kind = RowKind::mail;
            continue;
        }
        if (opened && !seen) {
            static constexpr View prefixes[]{L"index ", L"old mode ", L"new mode ", L"deleted file mode ",
                L"new file mode ", L"rename from ", L"rename to ", L"copy from ", L"copy to ", L"similarity index ",
                L"dissimilarity index ", L"mode change ", L"====="};
            if (std::ranges::any_of(prefixes, [&](View p) { return line.starts_with(p); })) {
                row.kind = RowKind::meta;
                continue;
            }
            if (line.starts_with(L"Binary files ") || line == L"GIT binary patch") {
                ++binaries;
                payload = line == L"GIT binary patch";
                row.kind = RowKind::meta;
                continue;
            }
        }
        if (opens) {
            if (files.empty()) begin(i, {});
            h = next;
            oldNo = h.oldStart;
            newNo = h.newStart;
            oldLeft = h.oldLength;
            newLeft = h.newLength;
            inHunk = h.parents > 1 || oldLeft || newLeft;
            preamble = false;
            opened = seen = true;
            row.kind = RowKind::hunk;
            row.marks = h.parents;
            row.oldNumber = h.oldStart;
            row.newNumber = h.newStart;
            ++diff->hunks;
            diff->combined = diff->combined || h.parents > 1;
            diff->largest = std::max({diff->largest, h.oldStart + h.oldLength, h.newStart + h.newLength});
            continue;
        }
        if (line.starts_with(L'\\')) {
            row.kind = RowKind::note;
            continue;
        }
        if (line == L"-- " || line == L"--") {
            trailer = true;
            row.kind = RowKind::trailer;
            continue;
        }
        if (seen && h.parents == 1 && !line.empty() && (line[0] == L' ' || line[0] == L'+' || line[0] == L'-')) {
            // A body line the hunk counts did not announce (hand-edited patch): keep numbering.
            row.marks = 1;
            if (line[0] == L' ') {
                row.kind = RowKind::context;
                row.oldNumber = oldNo++;
                row.newNumber = newNo++;
            } else if (line[0] == L'-') {
                row.kind = RowKind::removed;
                row.oldNumber = oldNo++;
            } else {
                row.kind = RowKind::added;
                row.newNumber = newNo++;
            }
            tally(row);
            continue;
        }
        row.kind = RowKind::plain;
    }
    if (!diff->hunks && !binaries) return nullptr;
    return diff;
}

// Mail header keys ("Subject:", "Signed-off-by:", "commit") and the +++--- bars of a diffstat.
void mailSpans(View raw, std::vector<syntax::Span>& spans) {
    const auto colon = raw.find(L':');
    if (raw.starts_with(L"commit ")) {
        spans.push_back({0, 6, syntax::Kind::keyword});
    } else if (colon != npos && colon > 0 && colon < 24 && raw.substr(0, colon).find(L' ') == npos) {
        spans.push_back({0, static_cast<uint32_t>(colon + 1), syntax::Kind::property});
    } else if (const auto bar = raw.rfind(L'|'); bar != npos) {
        size_t p = bar + 1;
        while (p < raw.size() && (raw[p] == L' ' || digit(raw[p]))) ++p;
        size_t plus = p;
        while (plus < raw.size() && raw[plus] == L'+') ++plus;
        size_t minus = plus;
        while (minus < raw.size() && raw[minus] == L'-') ++minus;
        if (minus == raw.size() && minus > p) {
            spans.push_back({static_cast<uint32_t>(p), static_cast<uint32_t>(plus - p), syntax::Kind::added});
            spans.push_back({static_cast<uint32_t>(plus), static_cast<uint32_t>(minus - plus), syntax::Kind::removed});
        }
    }
}
}

std::shared_ptr<const Diff> diffOf(const Model& model) {
    if (model.extension != ".diff" && model.extension != ".patch") return nullptr;
    std::scoped_lock lock(model.guard);
    if (!model.diffParsed) {
        model.diff = parse(model);
        model.diffParsed = true;
    }
    return model.diff;
}

std::wstring diffSummary(const Document& doc, const Diff& diff) {
    const size_t n = diff.files.size();
    return std::format(L"{} {}, +{} -{}", n, doc.language.text(n == 1 ? L"file changed" : L"files changed"),
                       diff.additions, diff.deletions);
}

void diffDetails(const Document& doc, const Diff& diff, Properties& properties) {
    const auto label = [&](std::wstring_view english) { return std::wstring(doc.language.text(english)); };
    auto& d = properties.details;
    d.emplace_back(label(L"Files changed"), std::to_wstring(diff.files.size()));
    d.emplace_back(label(L"Additions"), std::to_wstring(diff.additions));
    d.emplace_back(label(L"Deletions"), std::to_wstring(diff.deletions));
}

Result<PreviewPage> diffPage(const Document& doc, const Model& model, const Diff& diff, UINT side, size_t first,
                             bool preview) {
    Sheet sheet(pageOf(doc, side, preview), preview, doc.language);
    const float edge = sheet.edge, step = sheet.step, margin = sheet.margin, font = sheet.font;
    const float advance = font * .55f;
    const bool light = sheet.light;
    const UINT addedBand = light ? 0xdafbe1 : 0x173a2a, removedBand = light ? 0xffd7d5 : 0x42202a,
               hunkBand = light ? 0xddf4ff : 0x1c2b44;

    float top = margin;
    if (preview) {
        sheet.strip(0, sheet.head, sheet.header());
        float x = margin;
        const float y = (sheet.head - step) / 2;
        const auto put = [&](const std::wstring& text, Typesetter::Ink ink) {
            sheet.print.draw(text, x, y, edge - x - margin, step, ink, {}, false, true);
            x += static_cast<float>(text.size() + 2) * advance;
        };
        const size_t count = diff.files.size();
        put(std::format(L"{} {}", count, doc.language.text(count == 1 ? L"file changed" : L"files changed")),
            Typesetter::plain);
        put(L"+" + std::to_wstring(diff.additions), Typesetter::added);
        put(L"-" + std::to_wstring(diff.deletions), Typesetter::removed);
        if (model.truncated) put(std::wstring(doc.language.text(L"First 2 MiB shown")), Typesetter::faint);
        top = sheet.head + margin * .6f;
    }
    const float bottom = preview ? sheet.height : sheet.height - step;
    const size_t total = diff.rows.size(), capacity = sheet.rows(top, bottom, preview);
    std::vector<size_t> picked;
    if (preview) {
        first = std::min(first, total > capacity ? total - capacity : 0);
        for (size_t i = first; i < std::min(total, first + capacity); ++i) picked.push_back(i);
    } else {
        // The card skips mail headers and git plumbing so the first screenful shows changes.
        first = 0;
        for (size_t i = 0; i < total && picked.size() < capacity; ++i) {
            const RowKind kind = diff.rows[i].kind;
            if (!diff.hunks || kind == RowKind::file || kind == RowKind::hunk || kind == RowKind::context ||
                kind == RowKind::added || kind == RowKind::removed)
                picked.push_back(i);
        }
    }

    const size_t digits = std::max<size_t>(2, digitsOf(diff.largest));
    const float number = static_cast<float>(digits) * advance;
    const float xOld = margin, xNew = diff.combined ? margin : margin + number + advance;
    const float xSign = preview ? xNew + number + advance : margin;
    const float gutterEnd = xSign - advance * .5f;
    const auto fileAt = [&](size_t index) -> const DiffFile* {
        const auto it = std::ranges::upper_bound(diff.files, index, {}, [](const DiffFile& f) -> size_t { return f.row; });
        return it == diff.files.begin() ? nullptr : &*std::prev(it);
    };

    const size_t allowance = spanAllowance(picked.size());
    std::vector<syntax::Span> spans;
    Shown shown;
    for (size_t k = 0; k < picked.size(); ++k) {
        const size_t index = picked[k];
        const float y = top + static_cast<float>(k) * step;
        const DiffRow& row = diff.rows[index];
        const View raw = model.line(index);
        spans.clear();
        switch (row.kind) {
        case RowKind::file: {
            sheet.strip(y, step, sheet.header());
            const DiffFile* file = fileAt(index);
            const std::wstring name = file && !file->name.empty() ? file->name : std::wstring(raw);
            float reserve = 0;
            if (preview && file) {
                const std::wstring plus = L"+" + std::to_wstring(file->added), minus = L"-" + std::to_wstring(file->removed);
                const std::wstring counts = plus + L" " + minus;
                const std::array<syntax::Span, 2> colors{{
                    {0, static_cast<uint32_t>(plus.size()), syntax::Kind::added},
                    {static_cast<uint32_t>(plus.size() + 1), static_cast<uint32_t>(minus.size()), syntax::Kind::removed}}};
                sheet.print.draw(counts, margin, y, edge - margin * 2, step, Typesetter::plain, colors, true);
                reserve = static_cast<float>(counts.size() + 1) * advance;
            }
            sheet.strong(name, margin, y, edge - margin * 2 - reserve, Typesetter::heading, true);
            break;
        }
        case RowKind::hunk: {
            sheet.strip(y, step, hunkBand);
            Head parsed;
            if (head(raw, parsed)) spans.push_back({0, static_cast<uint32_t>(parsed.end), syntax::Kind::keyword});
            show(raw, spans, shown);
            sheet.print.draw(shown.view, margin, y, edge - margin * 2, step, Typesetter::plain, spans, false, true);
            break;
        }
        case RowKind::context:
        case RowKind::added:
        case RowKind::removed: {
            const bool add = row.kind == RowKind::added, del = row.kind == RowKind::removed;
            if (add || del) sheet.strip(y, step, add ? addedBand : removedBand);
            if (preview) {
                const auto put = [&](uint32_t value, float x) {
                    sheet.print.draw(std::to_wstring(value), x, y, number, step, Typesetter::faint, {}, true);
                };
                if (!diff.combined && !add) put(row.oldNumber, xOld);
                if (!del) put(row.newNumber, xNew);
                sheet.canvas.fill({gutterEnd, y, gutterEnd + 1, y + step}, sheet.rule());
            }
            const size_t marks = std::max<size_t>(row.marks, 1);
            const View sign = raw.substr(0, std::min(marks, raw.size()));
            const View code = raw.substr(sign.size());
            sheet.print.draw(sign, xSign, y, (static_cast<float>(marks) + 1) * advance, step,
                             add ? Typesetter::added : del ? Typesetter::removed : Typesetter::faint);
            if (const DiffFile* file = fileAt(index); file && file->grammar) {
                syntax::Lexer lexer(*file->grammar);
                lexer.line(code, spans);
                if (spans.size() > allowance) spans.resize(allowance);
            }
            show(code, spans, shown);
            const float x = xSign + (static_cast<float>(marks) + .6f) * advance;
            sheet.print.draw(shown.view, x, y, edge - x - margin, step, Typesetter::plain, spans);
            break;
        }
        case RowKind::mail: {
            mailSpans(raw, spans);
            show(raw, spans, shown);
            if (raw.starts_with(L"Subject:"))
                sheet.strong(shown.view, margin, y, edge - margin * 2, Typesetter::plain, true);
            else
                sheet.print.draw(shown.view, margin, y, edge - margin * 2, step, Typesetter::plain, spans, false, true);
            break;
        }
        default: {
            show(raw, spans, shown);
            const float x = row.kind == RowKind::note ? xSign + advance : xSign;
            sheet.print.draw(shown.view, x, y, edge - x - margin, step,
                             row.kind == RowKind::plain ? Typesetter::plain : Typesetter::faint, {}, false, true);
            break;
        }
        }
    }
    if (!preview) sheet.print.extension_badge(doc.extension, edge, bottom, font, step, margin);
    return PreviewPage{sheet.canvas.finish(), first, picked.size(), total > picked.size() ? total : 0};
}
}
