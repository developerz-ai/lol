#pragma once

#include "lol/agent/ask.hpp"
#include "lol/app/json_events.hpp"
#include "lol/app/title.hpp"
#include "lol/tools/state.hpp"
#include "lol/ui/report.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::app {

// Where the lol is: what `state.json` holds, and what its changes are told from.
struct LinkNow {
    struct Ask {
        std::vector<JsonEvents::Question> questions;
        // The first options are taken then; unset: they wait for the user.
        std::optional<std::chrono::system_clock::time_point> until{};
        std::string go_on{}; // the command that answers them, where lol does not stay for it (`-p`)

        bool operator==(const Ask&) const = default;
    };

    std::string cwd{};
    std::string model{}; // main's ref
    RunState state = RunState::idle;
    std::string reason{};
    std::string goal{}; // the line the run was started with; empty: none yet
    std::optional<std::chrono::system_clock::time_point> started_at{};
    std::vector<tools::TodoItem> todo{};
    std::vector<ui::PrOutcome> prs{};
    JsonEvents::Status numbers{};
    std::optional<Ask> ask{};
    bool works = false; // a run or a plain line is at work

    bool operator==(const LinkNow&) const = default;
};

// The lines of `events.jsonl` (contracts § 14): those of `lol --json`, each with its time, and the
// ones only a link has.
class LinkEvents final : public JsonEvents {
public:
    LinkEvents(Write write, Scrub scrub)
        : JsonEvents(std::move(write), std::move(scrub), /*stamped=*/true) {}

    void hello(std::string_view cwd);
    // What the user entered.
    void say(std::string_view text);
    void state(RunState state, std::string_view reason);
    void todo(const std::vector<tools::TodoItem>& items);
    void prs(const std::vector<ui::PrOutcome>& prs);
    void asks(const LinkNow::Ask& ask);
    void answered(const std::vector<agent::Decision>& decisions);
    // `measured`: what lol saw of it; null when nothing ran.
    void ended(RunState state, std::string_view report, const ui::Report* measured);
    void bye();

    // What `state.json` says of `now`, in `session`, `changed_at` being when its state last did.
    [[nodiscard]] std::string state_file(const LinkNow& now,
                                         std::string_view session,
                                         std::chrono::system_clock::time_point changed_at,
                                         std::chrono::seconds elapsed) const;

private:
    // What the event and the file say of it alike.
    void put(boost::json::object& to, const LinkNow::Ask& ask) const;
};

// `text`, or when it is longer than `max` bytes its start up to a whole character and how long it
// was: `… (51200 bytes)`.
[[nodiscard]] std::string shortened(std::string_view text, std::size_t max);

} // namespace lol::app
