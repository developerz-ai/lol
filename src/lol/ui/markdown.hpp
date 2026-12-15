#pragma once

#include "lol/ui/style.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

// Assistant text → terminal lines: md4c parses, this renders ANSI (10-ui § Scrollback).
// Streaming: completed blocks render as they close; the open block stays raw until it does.
namespace lol::ui {

// A whole markdown document rendered to lines of at most `width` columns (code blocks excepted:
// they keep their lines so copy-paste works). Top-level blocks are separated by one blank line.
[[nodiscard]] std::vector<std::string>
render_markdown(std::string_view markdown, std::size_t width, const Style& style);

// Bytes at the front of `markdown` that form complete blocks: up to the last blank line, closing
// code fence or ATX heading line outside an open fence. 0 when no block is complete yet.
[[nodiscard]] std::size_t complete_prefix(std::string_view markdown) noexcept;

class MarkdownStream {
public:
    MarkdownStream(std::size_t width, Style style) noexcept;

    // Appends a text delta; returns the lines of every block it completed (often none).
    [[nodiscard]] std::vector<std::string> feed(std::string_view delta);

    // The open block's raw text, for a live preview until it completes.
    [[nodiscard]] std::string_view pending() const noexcept { return buffer_; }

    // Renders what is still open and resets for the next message.
    [[nodiscard]] std::vector<std::string> finish();

    void set_width(std::size_t width) noexcept { width_ = width; }

private:
    [[nodiscard]] std::vector<std::string> render(std::string_view markdown);

    std::string buffer_;
    std::size_t width_;
    Style style_;
    bool emitted_ = false;
};

} // namespace lol::ui
