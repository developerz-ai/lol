#pragma once

// A tolerant HTML tokenizer + tree builder, main-content extraction and HTML → markdown
// (contracts § 3a). Pure: no I/O, table- and golden-tested. Not a spec-complete HTML5 parser:
// good enough for the pages an agent reads (articles, docs, READMEs, issue pages, search results).

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::tools::web {

struct Node {
    std::string tag; // lowercase; empty for a text node
    std::vector<std::pair<std::string, std::string>> attrs;
    std::string text; // text nodes only (entities decoded)
    std::vector<std::unique_ptr<Node>> children;
    Node* parent = nullptr;

    [[nodiscard]] bool is_text() const noexcept { return tag.empty(); }

    [[nodiscard]] std::string_view attr(std::string_view name) const noexcept;
    [[nodiscard]] bool has_attr(std::string_view name) const noexcept;
    [[nodiscard]] bool has_class(std::string_view cls) const noexcept;
};

// The document root (tag "#document").
[[nodiscard]] std::unique_ptr<Node> parse_html(std::string_view html);

// All elements with the tag ("" = every element), document order.
[[nodiscard]] std::vector<const Node*> find_all(const Node& root, std::string_view tag);
// Text content, whitespace collapsed and trimmed.
[[nodiscard]] std::string text_of(const Node& node);

[[nodiscard]] std::string decode_entities(std::string_view text);
// ref resolved against base (absolute, relative, scheme-relative); nullopt when unparseable.
[[nodiscard]] std::optional<std::string> resolve_url(std::string_view base, std::string_view ref);

struct Page {
    std::string title;
    std::string markdown;
};

// main_only: the article / main / densest block with page chrome dropped; else the whole body.
[[nodiscard]] Page extract(std::string_view html, std::string_view base_url, bool main_only = true);

// The target of <meta http-equiv="refresh" content="N; url=…"> (unresolved), if any.
[[nodiscard]] std::optional<std::string> meta_refresh(std::string_view html);

} // namespace lol::tools::web
