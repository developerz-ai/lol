#pragma once

#include "lol/ui/error.hpp"
#include "lol/ui/keys.hpp"
#include "lol/ui/picker.hpp"
#include "lol/ui/screen.hpp"
#include "lol/ui/style.hpp"

#include <cstddef>
#include <expected>
#include <functional>
#include <string>
#include <vector>

// A slider over a few words: ←/→ moves, Enter takes it, Esc leaves it as it was (`/effort`,
// `/autocompact`). What the marked one means stands below.
namespace lol::ui {

class Choice {
public:
    struct Option {
        std::string word;
        std::string means;
    };

    // What the two ends of the slider stand for: `Faster`, `Smarter`.
    struct Ends {
        std::string left{};
        std::string right{};
    };

    // `at`: the one that holds now, marked at first.
    Choice(std::string title, Ends ends, std::vector<Option> options, std::size_t at);

    FormState key(const Key& key);

    [[nodiscard]] std::size_t at() const noexcept { return at_; }

    // The title, the ends, the slider, its words, what the marked one means, the keys. Without the
    // columns for all of them, the marked word alone.
    [[nodiscard]] std::vector<std::string> render(std::size_t width, const Style& style) const;

private:
    std::string title_;
    Ends ends_;
    std::vector<Option> options_; // never empty
    std::size_t at_;
};

// Runs `choice` in the screen's frame rows until it finishes; the index taken. Esc, and
// `give_way` once it says so → Code::cancelled.
[[nodiscard]] std::expected<std::size_t, Error>
run_choice(Screen& screen,
           KeySource& keys,
           Choice& choice,
           const Style& style,
           const std::function<bool()>& give_way = {});

} // namespace lol::ui
