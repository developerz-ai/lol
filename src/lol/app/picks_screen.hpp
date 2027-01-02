#pragma once

#include "lol/agent/ask.hpp"
#include "lol/ui/picks.hpp"
#include "lol/ui/style.hpp"

#include <chrono>
#include <cstddef>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::app {

// `ask` on the REPL's screen: the picks, how long they still wait, and which line typed meanwhile
// answers one. The run waits in ask(), the REPL thread brings keys and lines, the ticker draws.
class PicksScreen final : public agent::Asker {
public:
    struct Deps {
        std::function<std::string(std::string_view)> clean; // a model's text, safe to show
        std::function<void()> changed;                      // draw again; called without a lock
        std::function<void(const std::vector<agent::Decision>&)> decided;
    };

    explicit PicksScreen(Deps deps) : deps_(std::move(deps)) {}

    boost::asio::awaitable<std::vector<agent::Decision>> ask(std::vector<agent::Question> questions,
                                                             bool waits) override;

    void decided(const std::vector<agent::Decision>& decisions) override {
        deps_.decided(decisions);
    }

    // False when no picks are on the screen: the key or the line is for someone else.
    bool key(ui::PicksKey key);
    // `elsewhere`: the line was not typed on the prompt, so what stands there says nothing of it.
    bool answer(const std::string& line, bool elsewhere = false);
    // One option of each, by index; false when none wait, or these do not fit them.
    [[nodiscard]] bool choose(std::span<const std::size_t> options);
    // What stands on the prompt now.
    void typing(std::string_view input);

    // How many picks wait; 0 = none are on the screen.
    [[nodiscard]] std::size_t waiting() const;

    // The questions on the screen, their texts safe to show, and until when they wait.
    struct Open {
        std::vector<agent::Question> questions;
        std::optional<std::chrono::system_clock::time_point> until; // unset: for the user
    };

    [[nodiscard]] std::optional<Open> open() const;
    // In at most `rows` rows; with none a line typed meanwhile answers nothing.
    [[nodiscard]] std::vector<std::string>
    render(std::size_t width, std::size_t rows, const ui::Style& style);

private:
    class Shown;

    void wait_again_locked();

    Deps deps_;
    mutable std::mutex mutex_;
    std::optional<ui::PicksForm> form_;
    bool waits_ = false; // for the user, however long
    // The answers are taken as they are then; unset when it waits.
    std::optional<std::chrono::steady_clock::time_point> until_;
    std::chrono::system_clock::time_point until_by_clock_; // the same, for who shows a time
    bool typing_ = false;                                  // text stands on the prompt
    bool begun_ = false; // it stood there before the picks came: that line is no answer
    bool seen_ = false;  // the marked pick is on the screen
};

} // namespace lol::app
