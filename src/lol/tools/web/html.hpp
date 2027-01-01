#pragma once

// A tolerant HTML tokenizer + tree builder, main-content extraction and HTML → markdown
// (contracts § 3a). Pure: no I/O, table- and golden-tested. Not a spec-complete HTML5 parser:
// good enough for the pages an agent reads (articles, docs, READMEs, issue pages, search results).

#include <cstddef>
#include <memory>
#include <optional>
#include <stop_token>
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

    // What extract() measured in its one pass over the tree (parse_html leaves these zero).
    struct Facts {
        bool chrome = false;      // page chrome, or never shown: not content
        bool pruned = false;      // chrome, or inside chrome
        bool holds_main = false;  // an ancestor of the page's main content: never chrome by markup
        bool holds_block = false; // a block below it: a container, whatever its tag is
        bool holds_code = false;  // a table or a code block below it: as a table, it is layout
        bool sample = false;    // a <code> of several lines on its own: a code block without <pre>
        std::size_t text = 0;   // visible text bytes, whitespace collapsed, chrome left out
        std::size_t links = 0;  // the part of `text` inside links
        std::size_t commas = 0; // in `text`
    } facts{};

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
// Windows-1252 (and Latin-1, which browsers read as it, WHATWG Encoding) as UTF-8.
[[nodiscard]] std::string windows1252_to_utf8(std::string_view text);
// A URL as a request line takes it: surrounding spaces and line breaks dropped, a host outside
// ASCII as the DNS has it (ascii_host), and what RFC 3986 never allows (non-ASCII bytes, spaces,
// `[` past the host, a '%' that begins no escape …) percent-encoded; everything else stays.
[[nodiscard]] std::string encode_url(std::string_view url);
// ref resolved against base (absolute, relative, scheme-relative), both as pages write them;
// nullopt when unparseable.
[[nodiscard]] std::optional<std::string> resolve_url(std::string_view base, std::string_view ref);

struct Page {
    std::string title;
    std::string markdown;
};

// main_only: the article / main / densest block with page chrome dropped; else the whole body.
// Links are written once: to the page's own host as a path, a repeated or in-page one as its text.
// Linear in the page; a stop request returns an empty page early (it runs on the blocking pool).
[[nodiscard]] Page extract(std::string_view html,
                           std::string_view base_url,
                           bool main_only = true,
                           std::stop_token stop = {});

// The target of <meta http-equiv="refresh" content="N; url=…"> (unresolved) in the first 64 KB, if
// any, when N is at most 5 s: a later refresh is a page that reloads itself, not a redirect.
[[nodiscard]] std::optional<std::string> meta_refresh(std::string_view html);

} // namespace lol::tools::web
