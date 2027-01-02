#pragma once

#include "lol/ui/style.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The up-front picks (10-ui § Up-front picks): a pure state machine, keys in and rows out. It
// stands in the frame rows under the prompt, which stays the user's.
namespace lol::ui {

// `{}` keeps GCC's -Wmissing-field-initializers quiet for designated initializers that
// leave fields out; clang-tidy calls it redundant.
// NOLINTBEGIN(readability-redundant-member-init)
struct Pick {
    std::string question{};
    std::vector<std::string> options{}; // the recommended one first
    std::string why{};
    std::size_t chosen = 0;
    std::string own{};    // what the user typed instead of an option
    bool touched = false; // the user set it

    [[nodiscard]] const std::string& answer() const {
        return own.empty() ? options.at(chosen) : own;
    }
};

// NOLINTEND(readability-redundant-member-init)

enum class PicksKey : std::uint8_t { up, down, left, right, enter };

class PicksForm {
public:
    // At least one pick, each with at least one option.
    explicit PicksForm(std::vector<Pick> picks) : picks_(std::move(picks)) {}

    // Whether the key changed something, which restarts the wait.
    bool key(PicksKey key);
    // The user's own words for the marked pick; the next one is marked then.
    void answer(std::string text);
    // One option of each pick, by index, and every pick is accepted. False, and nothing changed:
    // these are not as many as there are picks, or one is no option of its pick.
    [[nodiscard]] bool choose(std::span<const std::size_t> options);

    // Every pick is as the user wants it.
    [[nodiscard]] bool accepted() const noexcept { return accepted_; }

    [[nodiscard]] const std::vector<Pick>& picks() const noexcept { return picks_; }

    // `left`: until the answers are taken as they stand. Unset: a message's questions, which wait
    // for the user, and which Esc ends. At most `rows` rows: the marked pick is among them, whole
    // unless it alone takes more.
    [[nodiscard]] std::vector<std::string> render(std::size_t width,
                                                  std::size_t rows,
                                                  std::optional<std::chrono::seconds> left,
                                                  const Style& style) const;

private:
    std::vector<Pick> picks_;
    std::size_t row_ = 0;
    bool accepted_ = false;
};

} // namespace lol::ui
