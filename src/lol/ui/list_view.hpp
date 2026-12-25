#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// A list in groups, each under its heading, on a screen with less room than it takes: which of its
// lines show. Pure (`/model`'s two lists).
namespace lol::ui {

struct ListLine {
    enum class Kind : std::uint8_t {
        heading,
        row,
        more, // `+N more` under the rows of a group
    } kind;
    std::size_t group = 0;
    std::size_t n = 0; // which row, or how many more
};

struct ListView {
    std::vector<ListLine> lines{};
    std::span<const ListLine> below{}; // cut off; the view leaves a row to say so, from three on
};

// The lines in view: down to the marked one, or to the `+N more` right under it. When the list has
// headings, the first line is one: that of the group which goes on there.
[[nodiscard]] ListView
lines_in_view(std::span<const ListLine> lines, std::size_t marked, std::size_t rows);

} // namespace lol::ui
