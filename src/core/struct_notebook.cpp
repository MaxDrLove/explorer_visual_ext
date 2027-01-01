#include "struct_flow.h"
#include "struct_model.h"
#include <algorithm>
#include <format>
#include <list>
#include <mutex>

namespace eve::structured {
namespace {
using flow::Kind;
using flow::Marker;
using json::Value;

constexpr size_t kMaxCells = 20000, kMaxItems = 200000;
constexpr size_t kSourceLimit = 512 * 1024, kOutputLimit = 256 * 1024;
constexpr size_t kPayloadLimit = 64 * MiB;    // base64 text of one picture
constexpr size_t kPictureBudget = 64 * MiB;   // scaled pictures kept between two page renders
constexpr UINT kOrange = 0xf37726;            // the colour of Jupyter's logo
constexpr UINT kUnreadable = ~0u;

// A notebook string is either one JSON string or an array of lines.
std::string textOf(Value v, size_t limit) {
    if (v.isString()) return v.string(limit);
    std::string out;
    if (v.isArray()) {
        v.elements([&](Value part) {
            if (out.size() >= limit) return false;
            if (part.isString()) out += part.string(limit - out.size());
            return true;
        });
    }
    return out;
}
// Tracebacks are arrays of strings that are already lines.
std::string linesOf(Value v, size_t limit) {
    if (!v.isArray()) return textOf(v, limit);
    std::string out;
    v.elements([&](Value part) {
        if (out.size() >= limit) return false;
        if (!out.empty()) out += '\n';
        if (part.isString()) out += part.string(limit - out.size());
        return true;
    });
    return out;
}
std::string_view trimmedView(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}
// Text of the first ATX heading, markup removed.
std::wstring headingIn(std::string_view source) {
    bool fenced = false;
    for (const auto line : splitLines(source, 400)) {
        const auto t = trimmedView(line);
        if (t.starts_with("```") || t.starts_with("~~~")) {
            fenced = !fenced;
            continue;
        }
        if (fenced || t.empty() || t[0] != '#') continue;
        size_t hashes = 0;
        while (hashes < t.size() && t[hashes] == '#') ++hashes;
        if (hashes > 6 || (hashes < t.size() && t[hashes] != ' ' && t[hashes] != '\t')) continue;
        std::wstring text;
        std::vector<Run> runs;
        flow::inlineStyle(tidy(widen(trimmedView(t.substr(hashes)).substr(0, 400))), text, runs);
        while (!text.empty() && (text.back() == L'#' || text.back() == L' ')) text.pop_back();
        if (!text.empty()) return clip(text, 160);
    }
    return {};
}

struct Item {
    enum class Type : uint8_t { text, stderrText, error, image, placeholder };
    Type type{};
    bool result{};   // an execute_result, shown with Out[n]
    bool markup{};   // HTML to flatten
    int32_t count = -1;
    Value value;        // text, traceback or base64 payload
    std::string label;  // error headline or placeholder text
    UINT width{}, height{};   // natural size of a picture once measured
};
struct Cell {
    enum class Type : uint8_t { markdown, code, raw, heading };
    Type type{};
    int32_t count = -1;
    int level = 1;
    Value source;
    size_t first = 0, outputs = 0;   // range of Notebook::items_
};

struct Picture {
    uint32_t item;
    UINT width, height;
    Bitmap bitmap;
};

class Notebook final : public Model {
public:
    explicit Notebook(Buffer text) : text_(std::move(text)) {}
    [[nodiscard]] bool parse(Value root);
    [[nodiscard]] std::string_view source() const noexcept { return chars(text_); }

    Bitmap thumbnail(const Document& doc, UINT side) override;
    PreviewPage page(const Document& doc, UINT side, size_t first) override;
    Properties properties(const Document& doc) override;

private:
    Buffer text_;
    std::mutex mutex_;
    std::vector<Cell> cells_;
    std::vector<Item> items_;
    int major_ = 0, minor_ = 0;
    size_t hiddenCells_ = 0, markdownCells_ = 0, codeCells_ = 0, rawCells_ = 0, outputs_ = 0, images_ = 0;
    std::string kernelName_, kernelId_, languageName_, languageVersion_, extension_;
    std::wstring heading_;
    std::vector<std::pair<std::pair<UINT, LANGID>, std::shared_ptr<flow::Layout>>> layouts_;
    std::list<Picture> pictures_;
    size_t pictureBytes_ = 0;

    void readMetadata(Value metadata);
    void readCells(Value list);
    void readOutput(Value out, int32_t cellCount);
    void bundle(Value data, bool result, int32_t count);
    void add(Item item);

    [[nodiscard]] std::wstring title(const Document& doc) const;
    [[nodiscard]] std::shared_ptr<flow::Layout> layout(const Document& doc, UINT side);
    void layoutItem(flow::Builder& builder, const flow::Layout& layout, size_t index);
    void measure(Item& item);
    [[nodiscard]] Result<wil::com_ptr<IWICBitmapSource>> decode(const Item& item) const;
    [[nodiscard]] const Bitmap* picture(uint32_t item, UINT width, UINT height);
    void header(Painter& painter, const flow::Layout& layout, const Document& doc);
    Bitmap card(const Document& doc, UINT side);
};

void Notebook::add(Item item) {
    if (items_.size() < kMaxItems) items_.push_back(std::move(item));
}

void Notebook::readMetadata(Value metadata) {
    std::string specLanguage;
    metadata.members([&](std::string_view key, Value v) {
        if (key == "kernelspec") {
            v.members([&](std::string_view k, Value x) {
                if (k == "display_name") kernelName_ = x.string(120);
                else if (k == "name") kernelId_ = x.string(120);
                else if (k == "language") specLanguage = x.string(60);
            });
        } else if (key == "language_info") {
            v.members([&](std::string_view k, Value x) {
                if (k == "name") languageName_ = x.string(60);
                else if (k == "version") languageVersion_ = x.string(60);
                else if (k == "file_extension") extension_ = x.string(16);
            });
        }
    });
    if (languageName_.empty()) languageName_ = specLanguage;
    if (kernelName_.empty()) kernelName_ = kernelId_;
    if (extension_.empty() || extension_.front() != '.') extension_ = flow::extensionForLanguage(languageName_);
    if (extension_.empty()) extension_ = flow::extensionForLanguage(kernelId_);
}

// One mime bundle (nbformat 4 `data`, or the output itself in nbformat 3): the best representation becomes an item.
void Notebook::bundle(Value data, bool result, int32_t count) {
    Value image, plain, html, markdown, latex;
    std::string other, imageMime;
    data.members([&](std::string_view key, Value v) {
        if (key == "image/png" || key == "png") {
            image = v;
            imageMime = "image/png";
        } else if ((key == "image/jpeg" || key == "jpeg") && imageMime != "image/png") {
            image = v;
            imageMime = "image/jpeg";
        } else if ((key == "image/gif" || key == "gif") && imageMime.empty()) {
            image = v;
            imageMime = "image/gif";
        } else if (key == "text/plain" || key == "text") plain = v;
        else if (key == "text/html" || key == "html") html = v;
        else if (key == "text/markdown") markdown = v;
        else if (key == "text/latex" || key == "latex") latex = v;
        else if (other.empty() && (key.find('/') != key.npos || key == "svg" || key == "javascript" || key == "pdf" || key == "json")) {
            other = key == "svg" ? "image/svg+xml" : std::string(key);
        }
    });
    Item item{.result = result, .count = count};
    if ((image.isString() || image.isArray()) && !imageMime.empty()) {
        item.type = Item::Type::image;
        item.value = image;
        item.label = imageMime;
        ++images_;
    } else if (plain.isString() || plain.isArray()) {
        item.type = Item::Type::text;
        item.value = plain;
    } else if (html.isString() || html.isArray()) {
        item.type = Item::Type::text;
        item.value = html;
        item.markup = true;
    } else if (markdown.isString() || markdown.isArray()) {
        item.type = Item::Type::text;
        item.value = markdown;
    } else if (latex.isString() || latex.isArray()) {
        item.type = Item::Type::text;
        item.value = latex;
    } else if (!other.empty()) {
        item.type = Item::Type::placeholder;
        item.label = "[" + other.substr(0, 80) + "]";
    } else return;
    add(std::move(item));
}

void Notebook::readOutput(Value out, int32_t cellCount) {
    if (!out.isObject()) return;
    ++outputs_;
    std::string type, stream, ename, evalue;
    Value text, data, traceback;
    int32_t count = -1;
    out.members([&](std::string_view key, Value v) {
        if (key == "output_type") type = v.string(24);
        else if (key == "name" || key == "stream") stream = v.string(16);
        else if (key == "text") text = v;
        else if (key == "data") data = v;
        else if (key == "ename") ename = v.string(200);
        else if (key == "evalue") evalue = v.isString() ? v.string(600) : std::string(v.source().substr(0, 200));
        else if (key == "traceback") traceback = v;
        else if (key == "execution_count" || key == "prompt_number") count = static_cast<int32_t>(std::clamp<int64_t>(v.integer().value_or(-1), -1, 2'000'000'000));
    });
    if (type == "stream") {
        Item item{.count = -1};
        item.type = stream == "stderr" ? Item::Type::stderrText : Item::Type::text;
        item.value = text;
        add(std::move(item));
    } else if (type == "error" || type == "pyerr") {
        Item item{.count = -1};
        item.type = Item::Type::error;
        item.value = traceback;
        item.label = ename.empty() ? evalue : (evalue.empty() ? ename : ename + ": " + evalue);
        add(std::move(item));
    } else if (type == "execute_result" || type == "pyout" || type == "display_data") {
        bundle(data.isObject() ? data : out, type != "display_data", count >= 0 ? count : cellCount);
    }
}

void Notebook::readCells(Value list) {
    list.elements([&](Value cell) {
        if (!cell.isObject()) return true;
        if (cells_.size() >= kMaxCells) {
            ++hiddenCells_;
            const auto kind = cell.member("cell_type").string(24);
            if (kind == "markdown" || kind == "heading") ++markdownCells_;
            else if (kind == "code") ++codeCells_;
            else if (kind == "raw") ++rawCells_;
            return true;
        }
        Cell c;
        std::string type;
        Value outputs;
        cell.members([&](std::string_view key, Value v) {
            if (key == "cell_type") type = v.string(24);
            else if (key == "source" || key == "input") c.source = v;
            else if (key == "execution_count" || key == "prompt_number") c.count = static_cast<int32_t>(std::clamp<int64_t>(v.integer().value_or(-1), -1, 2'000'000'000));
            else if (key == "outputs") outputs = v;
            else if (key == "level") c.level = static_cast<int>(std::clamp<int64_t>(v.integer().value_or(1), 1, 6));
        });
        if (type == "markdown") c.type = Cell::Type::markdown;
        else if (type == "code") c.type = Cell::Type::code;
        else if (type == "raw") c.type = Cell::Type::raw;
        else if (type == "heading") c.type = Cell::Type::heading;
        else return true;
        switch (c.type) {
        case Cell::Type::markdown:
        case Cell::Type::heading: ++markdownCells_; break;
        case Cell::Type::code: ++codeCells_; break;
        case Cell::Type::raw: ++rawCells_; break;
        }
        if ((c.type == Cell::Type::markdown || c.type == Cell::Type::heading) && heading_.empty() && markdownCells_ <= 64) {
            const auto source = textOf(c.source, 16384);
            heading_ = c.type == Cell::Type::heading ? clip(tidyUtf8(trimmedView(source), 160), 160) : headingIn(source);
        }
        if (c.type == Cell::Type::code) {
            c.first = items_.size();
            outputs.elements([&](Value out) { readOutput(out, c.count); });
            c.outputs = items_.size() - c.first;
        }
        cells_.push_back(std::move(c));
        return true;
    });
}

bool Notebook::parse(Value root) {
    if (!root.isObject()) return false;
    Value metadata, cells, sheets;
    root.members([&](std::string_view key, Value v) {
        if (key == "nbformat") major_ = static_cast<int>(v.integer().value_or(0));
        else if (key == "nbformat_minor") minor_ = static_cast<int>(v.integer().value_or(0));
        else if (key == "metadata") metadata = v;
        else if (key == "cells") cells = v;
        else if (key == "worksheets") sheets = v;
    });
    if (!cells.isArray() && !sheets.isArray()) return false;
    readMetadata(metadata);
    if (cells.isArray()) readCells(cells);
    if (sheets.isArray()) sheets.elements([&](Value sheet) { readCells(sheet.member("cells")); });
    return true;
}

// ---- pictures --------------------------------------------------------------------------------------------------
Result<wil::com_ptr<IWICBitmapSource>> Notebook::decode(const Item& item) const {
    const auto text = textOf(item.value, kPayloadLimit);
    auto bytes = base64Decode(text, maxInput);
    if (!bytes) return std::unexpected(bytes.error());
    return decodeImage(*bytes);
}

void Notebook::measure(Item& item) {
    if (item.width) return;
    // The header of a PNG, JPEG or GIF is within the first bytes: no need to decode megabytes to learn the size.
    auto prefix = textOf(item.value, 262144);
    std::erase_if(prefix, [](char c) { return c == '\n' || c == '\r' || c == ' ' || c == '\t'; });
    prefix.resize(prefix.size() / 4 * 4);
    UINT w = 0, h = 0;
    if (auto bytes = base64Decode(prefix, 1 * MiB)) std::tie(w, h) = peekImageSize(*bytes);
    if (!validImage(w, h)) {
        w = h = 0;
        if (auto image = decode(item)) THROW_IF_FAILED((*image)->GetSize(&w, &h));
    }
    if (validImage(w, h)) {
        item.width = w;
        item.height = h;
    } else item.width = item.height = kUnreadable;
}

const Bitmap* Notebook::picture(uint32_t index, UINT width, UINT height) {
    for (auto at = pictures_.begin(); at != pictures_.end(); ++at) {
        if (at->item != index || at->width != width || at->height != height) continue;
        pictures_.splice(pictures_.begin(), pictures_, at);
        return &pictures_.front().bitmap;
    }
    auto image = decode(items_[index]);
    if (!image) return nullptr;
    auto scaled = scaleTo(image->get(), width, height);
    const size_t bytes = size_t{width} * height * 4;
    pictures_.push_front({index, width, height, std::move(scaled)});
    pictureBytes_ += bytes;
    while (pictureBytes_ > kPictureBudget && pictures_.size() > 1) {
        pictureBytes_ -= size_t{pictures_.back().width} * pictures_.back().height * 4;
        pictures_.pop_back();
    }
    return &pictures_.front().bitmap;
}

// ---- layout ----------------------------------------------------------------------------------------------------
void Notebook::layoutItem(flow::Builder& b, const flow::Layout& L, size_t index) {
    auto& item = items_[index];
    const auto marker = item.result ? Marker::out : Marker::none;
    switch (item.type) {
    case Item::Type::text:
    case Item::Type::stderrText: {
        auto text = stripAnsi(textOf(item.value, kOutputLimit));
        if (item.markup) text = htmlToText(text, kOutputLimit);
        if (text.empty()) break;
        b.lines(text, item.type == Item::Type::text ? Kind::out : Kind::err, marker, item.count, flow::kOutputLines);
        break;
    }
    case Item::Type::error: b.error(item.label, stripAnsi(linesOf(item.value, kOutputLimit))); break;
    case Item::Type::placeholder: b.placeholder(item.label, marker, item.count); break;
    case Item::Type::image: {
        measure(item);
        if (item.width == kUnreadable) {
            b.placeholder("[image]", marker, item.count);
            break;
        }
        const float maxW = L.width - L.font * .6f, maxH = static_cast<float>(L.side) * .62f;
        const float scale = std::min({1.f, maxW / static_cast<float>(item.width), maxH / static_cast<float>(item.height)});
        b.image(static_cast<uint32_t>(index), std::max<UINT>(1, static_cast<UINT>(std::lround(static_cast<float>(item.width) * scale))),
                std::max<UINT>(1, static_cast<UINT>(std::lround(static_cast<float>(item.height) * scale))), marker, item.count);
        break;
    }
    }
}

std::shared_ptr<flow::Layout> Notebook::layout(const Document& doc, UINT side) {
    const auto key = std::make_pair(side, doc.language.id);
    for (auto& [k, value] : layouts_)
        if (k == key) return value;
    auto built = std::make_shared<flow::Layout>();
    built->light = lightTheme();
    flow::geometry(*built, side);
    flow::Builder b(*built, doc.language, extension_);
    for (size_t c = 0; c < cells_.size() && !b.full(); ++c) {
        const auto& cell = cells_[c];
        switch (cell.type) {
        case Cell::Type::markdown: b.markdown(textOf(cell.source, kSourceLimit)); break;
        case Cell::Type::heading: b.heading(textOf(cell.source, kSourceLimit), cell.level); break;
        case Cell::Type::raw: b.lines(textOf(cell.source, kSourceLimit), Kind::fence, Marker::none, -1, flow::kCodeLines); break;
        case Cell::Type::code:
            b.code(textOf(cell.source, kSourceLimit), cell.count);
            for (size_t k = 0; k < cell.outputs && !b.full(); ++k) layoutItem(b, *built, cell.first + k);
            break;
        }
        if (c + 1 < cells_.size()) b.blank();
    }
    b.note(hiddenCells_);
    if (layouts_.size() >= 3) layouts_.erase(layouts_.begin());
    layouts_.emplace_back(key, built);
    return built;
}

std::wstring Notebook::title(const Document& doc) const {
    return heading_.empty() ? std::wstring(doc.language.text(L"Jupyter Notebook")) : heading_;
}

// ---- drawing ---------------------------------------------------------------------------------------------------
void Notebook::header(Painter& p, const flow::Layout& L, const Document& doc) {
    const auto& pal = p.pal;
    const auto side = static_cast<float>(L.side);
    p.fill(0, 0, side, L.head, pal.band);
    const float r = L.head * .27f, cy = L.head / 2, cx = L.margin + r;
    const auto disc = [&](float x, float y, float radius, UINT rgb) {
        p.canvas.target->FillEllipse(D2D1::Ellipse({x, y}, radius, radius), p.brush(rgb));
    };
    disc(cx, cy, r, kOrange);
    disc(cx - r * .95f, cy - r * .95f, r * .28f, pal.faint);
    disc(cx + r * .95f, cy + r * .95f, r * .2f, pal.faint);
    const float x = cx + r * 1.9f;
    std::wstring right = countNoun(cells_.size() + hiddenCells_, doc.language, L"cell", L"cells");
    if (!kernelName_.empty()) right = tidyUtf8(kernelName_, 40) + L"  \u00b7  " + right;
    const float size = L.font * 1.1f;
    const float rightWidth = std::min(Painter::proportional(right, L.font * .9f) + 4, (side - x) * .5f);
    p.text(title(doc), x, (L.head - size * 1.36f) / 2, side - x - rightWidth - L.margin * 2, L.head, pal.text, Align::left, size, true);
    p.text(right, side - L.margin - rightWidth, (L.head - L.font * .9f * 1.36f) / 2, rightWidth, L.head, pal.faint, Align::right, L.font * .9f, false);
}

PreviewPage Notebook::page(const Document& doc, UINT side, size_t first) {
    std::lock_guard lock(mutex_);
    const auto L = layout(doc, side);
    const size_t total = L->rows.size();
    const size_t base = std::min(first, total > L->capacity ? total - L->capacity : 0);
    const size_t visible = std::min(L->capacity, total - base);
    Canvas canvas(side);
    Painter painter(canvas, L->font, L->light, doc.language);
    painter.fill(0, 0, static_cast<float>(side), static_cast<float>(side), painter.pal.background);
    header(painter, *L, doc);
    std::map<uint32_t, wil::com_ptr<ID2D1Bitmap>> bitmaps;
    const flow::BitmapSource source = [&](uint32_t box) -> ID2D1Bitmap* {
        if (const auto found = bitmaps.find(box); found != bitmaps.end()) return found->second.get();
        auto& slot = bitmaps[box];
        const auto& b = L->boxes[box];
        if (const auto* bitmap = picture(b.item, b.width, b.height)) {
            THROW_IF_FAILED(canvas.target->CreateBitmap(D2D1::SizeU(b.width, b.height), bitmap->bits, b.width * 4,
                                                        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                                                        slot.put()));
        }
        return slot.get();
    };
    for (size_t k = 0; k < visible; ++k)
        flow::drawRow(painter, *L, L->rows[base + k], L->top + static_cast<float>(k) * L->step, source);
    flow::drawScrollThumb(painter, *L, base, visible, total);
    return PreviewPage{canvas.finish(), base, visible, total > visible ? total : 0};
}

Bitmap Notebook::card(const Document& doc, UINT side) {
    Canvas canvas(side);
    const auto S = static_cast<float>(side);
    Painter p(canvas, std::max(8.f, S * .05f), lightTheme(), doc.language);
    const auto& pal = p.pal;
    p.fill(0, 0, S, S, pal.background);
    const float band = S * .19f, m = S * .06f;
    p.fill(0, 0, S, band, kOrange);
    if (S >= 96) {
        const float size = S * .078f;
        p.text(title(doc), m, (band - size * 1.36f) / 2, S - m * 2, band, 0xffffff, Align::left, size, true);
    } else {
        p.fill(m, band * .38f, S * .6f, band * .62f, 0xffffff, .9f);
    }
    // The first lines of code, coloured like in the preview.
    const float top = band + m * .8f, bottom = S * .64f, size = S * .052f, lineHeight = size * 1.5f;
    p.rounded(m, top, S - m, bottom, S * .02f, pal.panel);
    p.fill(m, top, m + std::max(2.f, S * .012f), bottom, kOrange);
    const auto rows = static_cast<size_t>(std::max(1.f, (bottom - top - m * .5f) / lineHeight));
    syntax::Lexer lexer(syntax::grammarFor(extension_));
    std::vector<syntax::Span> spans;
    size_t drawn = 0;
    for (const auto& cell : cells_) {
        if (cell.type != Cell::Type::code || drawn >= rows) continue;
        const auto source = textOf(cell.source, 4096);
        for (const auto line : splitLines(source, 12)) {
            if (drawn >= rows) break;
            const auto text = tidyUtf8(line, 70);
            spans.clear();
            lexer.line(text, spans);
            if (trimmedView(line).empty()) continue;
            const float y = top + m * .35f + static_cast<float>(drawn) * lineHeight;
            if (S >= 96) p.fixed(text, m + m * .7f, y, S - m * 2.6f, lineHeight, pal.text, size, spans);
            else p.fill(m + m * .7f, y + lineHeight * .3f, m + m * .7f + std::min(S * .7f, static_cast<float>(text.size()) * size * .55f), y + lineHeight * .65f, pal.faint, .6f);
            ++drawn;
        }
        if (drawn) break;
    }
    // Counts; the bottom-right corner is left to the type badge.
    const float chipHeight = S * .075f, chipSize = S * .045f, reach = S * .62f;
    float x = m;
    const float y = bottom + m * .7f;
    if (S >= 96) {
        const std::pair<size_t, std::wstring> counts[]{{codeCells_, std::format(L"{} {}", countText(codeCells_, doc.language), doc.language.text(L"code"))},
                                                       {markdownCells_, std::format(L"{} {}", countText(markdownCells_, doc.language), doc.language.text(L"markdown"))},
                                                       {outputs_, countNoun(outputs_, doc.language, L"output", L"outputs")}};
        for (const auto& [n, label] : counts) {
            if (!n) continue;
            const float w = Painter::proportional(label, chipSize, true) + chipSize * 1.2f;
            if (x + w > reach) break;
            x += p.chip(label, x, y, chipHeight, pal.band, pal.text, chipSize) + m * .4f;
        }
        if (!kernelName_.empty() && S >= 160)
            p.text(tidyUtf8(kernelName_, 40), m, y + chipHeight + m * .5f, reach - m, chipHeight, pal.faint, Align::left, chipSize, false);
    }
    auto bitmap = canvas.finish();
    stampBadge(bitmap, doc);
    return bitmap;
}

Bitmap Notebook::thumbnail(const Document& doc, UINT side) {
    std::lock_guard lock(mutex_);
    size_t tried = 0;
    for (size_t i = 0; i < items_.size() && tried < 6; ++i) {
        if (items_[i].type != Item::Type::image) continue;
        ++tried;
        auto image = decode(items_[i]);
        if (!image) continue;
        auto bitmap = scale(image->get(), side);
        stampBadge(bitmap, doc);
        return bitmap;
    }
    return card(doc, side);
}

Properties Notebook::properties(const Document& doc) {
    std::lock_guard lock(mutex_);
    const auto& lang = doc.language;
    Properties p;
    p.lines = cells_.size() + hiddenCells_;
    p.encoding = L"UTF-8";
    p.comment = heading_;
    const auto total = cells_.size() + hiddenCells_;
    std::wstring cells = countText(total, lang);
    std::wstring parts;
    const auto part = [&](size_t n, std::wstring_view word) {
        if (!n) return;
        parts += std::format(L"{}{} {}", parts.empty() ? L"" : L", ", countText(n, lang), word);
    };
    part(markdownCells_, lang.text(L"markdown"));
    part(codeCells_, lang.text(L"code"));
    part(rawCells_, lang.text(L"raw"));
    if (!parts.empty()) cells += L" (" + parts + L")";
    p.details.emplace_back(std::wstring(lang.text(L"Cells")), cells);
    if (!kernelName_.empty()) p.details.emplace_back(std::wstring(lang.text(L"Kernel")), tidyUtf8(kernelName_, 120));
    if (!languageName_.empty())
        p.details.emplace_back(std::wstring(lang.text(L"Kernel language")),
                               tidyUtf8(languageVersion_.empty() ? languageName_ : languageName_ + " " + languageVersion_, 120));
    if (major_) p.details.emplace_back(L"nbformat", major_ >= 4 || minor_ ? std::format(L"{}.{}", major_, minor_) : std::to_wstring(major_));
    p.details.emplace_back(std::wstring(lang.text(L"Outputs")), countText(outputs_, lang));
    p.details.emplace_back(std::wstring(lang.text(L"Images")), countText(images_, lang));
    if (!heading_.empty()) p.details.emplace_back(std::wstring(lang.text(L"First heading")), heading_);
    return p;
}
}

Result<ModelPtr> openNotebook(Buffer text) {
    auto notebook = std::make_shared<Notebook>(std::move(text));
    auto root = parseJson(notebook->source());
    if (!root) return std::unexpected(root.error());
    if (!notebook->parse(*root)) return fail("Not a Jupyter notebook", WINCODEC_ERR_BADIMAGE);
    return ModelPtr(notebook);
}
}
