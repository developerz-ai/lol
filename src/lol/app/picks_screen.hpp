#pragma once

#include "lol/agent/ask.hpp"
#include "lol/ui/picks.hpp"
#include "lol/ui/style.hpp"

#include <chrono>
#include <cstddef>
#include <functional>
#include <mutex>
#include <optional>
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
    bool answer(const std::string& line);
    // What stands on the prompt now.
    void typing(std::string_view input);

    // How many picks wait; 0 = none are on the screen.
    [[nodiscard]] std::size_t waiting() const;
    [[nodiscard]] std::vector<std::string> render(std::size_t width, const ui::Style& style) const;

private:
    class Shown;

    void wait_again_locked();

    Deps deps_;
    mutable std::mutex mutex_;
    std::optional<ui::PicksForm> form_;
    bool waits_ = false; // for the user, however long
    // The answers are taken as they are then; unset when it waits.
    std::optional<std::chrono::steady_clock::time_point> until_;
    bool typing_ = false; // text stands on the prompt
    bool begun_ = false;  // it stood there before the picks came: that line is no answer
};

} // namespace lol::app
