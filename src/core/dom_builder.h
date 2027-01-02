#pragma once
#include "rich_dom.h"

// Builds a rich::Tree by code: what the Office, OpenDocument and Google handlers turn their documents into, so that the
// rich viewer (fonts, lists, tables, pictures, links, scrolling) draws them. Text is stored as given, never parsed, so
// nothing a document says can become markup. The builder stops adding once kMaxNodes elements and text nodes exist; every
// open() must still be paired with a close(), also when it returned nullptr.
namespace eve::rich {
class DomBuilder {
    Tree tree_;
    std::vector<Node*> open_;
    size_t count_{}, skipped_{};
    bool full_{};

public:
    DomBuilder() {
        tree_.root = makeElement("#document");
        open_.push_back(tree_.root.get());
    }
    [[nodiscard]] bool full() const noexcept { return full_; }
    [[nodiscard]] size_t nodes() const noexcept { return count_; }

    // Starts an element; the nodes added next go inside it until close(). Null when the tree is full.
    Node* open(std::string tag, std::vector<Attribute> attributes = {}) {
        if (skipped_ || !room()) {
            ++skipped_;
            return nullptr;
        }
        auto& node = open_.back()->add(makeElement(std::move(tag), std::move(attributes)));
        open_.push_back(&node);
        return &node;
    }
    void close() {
        if (skipped_) --skipped_;
        else if (open_.size() > 1) open_.pop_back();
    }
    // An element with no content (br, hr, img).
    void leaf(std::string tag, std::vector<Attribute> attributes = {}) {
        if (!skipped_ && room()) open_.back()->add(makeElement(std::move(tag), std::move(attributes)));
    }
    void text(std::wstring_view value) {
        if (value.empty() || skipped_ || !room()) return;
        open_.back()->add(makeText(std::wstring(value)));
    }
    // <tag>text</tag>
    void element(std::string tag, std::wstring_view value, std::vector<Attribute> attributes = {}) {
        open(std::move(tag), std::move(attributes));
        text(value);
        close();
    }
    [[nodiscard]] static Attribute attribute(std::string name, std::wstring value) {
        return {std::move(name), std::move(value)};
    }
    // Closes what is still open and hands the tree over.
    [[nodiscard]] Tree finish(std::wstring title = {}) {
        open_.resize(1);
        skipped_ = 0;
        tree_.title = std::move(title);
        tree_.truncated = full_;
        return std::move(tree_);
    }

private:
    bool room() {
        if (count_ >= kMaxNodes) {
            full_ = true;
            return false;
        }
        ++count_;
        return true;
    }
};
}
