#pragma once

#include <string>
#include <string_view>
#include <vector>

// Bracketed paste (10-ui § Implementation): what is pasted is text, never keys. A short paste
// stands on the prompt as it is; a long one, or one the prompt cannot show as it is, as a mark,
// `[pasted #1: 1000 lines]`, and is sent whole.
namespace lol::ui {

// The terminal puts these around a paste while the mode is on.
inline constexpr std::string_view kPasteStart = "\x1b[200~";
inline constexpr std::string_view kPasteEnd = "\x1b[201~";

// Pasted bytes as plain text: every line break is "\n", tabs stay; escape sequences and control
// characters are dropped, and bytes that are no UTF-8 become U+FFFD. The invisible characters that
// reorder text stay: a translated string has them, and it may go back into a file.
[[nodiscard]] std::string clean_paste(std::string_view bytes);

// The long pastes behind the marks. It outlives every prompt whose history may show one.
class Pastes {
public:
    // Keeps `text` and returns its mark. The spaces in a mark are no-break ones: the same words
    // typed by hand are not a mark, and Ctrl-W deletes one whole.
    [[nodiscard]] std::string keep(std::string text);

    // `line` with every whole mark replaced by its text. An edited one is only the characters it
    // shows; a mark inside a pasted text is part of that text.
    [[nodiscard]] std::string expand(std::string_view line) const;

private:
    struct Paste {
        std::string mark;
        std::string text;
    };

    std::vector<Paste> pastes_;
};

// Whether `text` can stand on the prompt as it is: a few lines, no tab (the editor cannot measure
// one), nothing that reorders what is shown, and nothing that reads as a mark.
[[nodiscard]] bool shows_whole(std::string_view text) noexcept;

} // namespace lol::ui
