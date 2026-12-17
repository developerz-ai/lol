#pragma once

#include "lol/agent/staffing.hpp"
#include "lol/app/list_refresher.hpp"
#include "lol/app/model_hub.hpp"
#include "lol/config/config.hpp"
#include "lol/config/env.hpp"
#include "lol/provider/seams.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/value.hpp>

#include <optional>
#include <string>
#include <vector>

// The facts behind auto staff: what the main model's profile serves, and Epoch's score index.
// The rules are agent::pick_staff().
namespace lol::app {

// Off by default: every role runs on main unless words name a model. LOL_AUTO_STAFF=1 turns it on
// until measured runs show it does better than main alone (docs/idea/04-commands.md § Auto staff).
[[nodiscard]] inline bool auto_staff_on(const config::EnvLookup& env) {
    return env("LOL_AUTO_STAFF") == "1";
}

struct AutoStaffDeps {
    const std::vector<config::Provider>& providers;
    ModelHub& hub;
    provider::Transport& transport;
    provider::KvCache& cache;
    const provider::Clock& clock;
    ListRefresher& refresher;
};

class AutoStaff {
public:
    explicit AutoStaff(AutoStaffDeps deps) : deps_(deps) {}

    // Cached facts answer at once, however old, and are asked for again in the background. Only a
    // first use waits for the network, a few seconds at most. Whatever is missing, the answer is
    // "main does it all", and the log says why.
    [[nodiscard]] boost::asio::awaitable<agent::StaffPicks> pick(std::string main_ref);

private:
    [[nodiscard]] boost::asio::awaitable<std::optional<provider::ScoreIndex>> scores();

    AutoStaffDeps deps_;
};

// A session keeps its staff across a resume: what lol.db holds of it.
[[nodiscard]] boost::json::value to_json(const agent::StaffPicks& picks);
[[nodiscard]] std::optional<agent::StaffPicks> picks_from_json(const boost::json::value& json);

// Saved picks still fit the config: every one is served by a configured provider of main's
// profile. A provider moved to another profile since must not take a work run's tokens.
[[nodiscard]] bool picks_in_profile(const agent::StaffPicks& picks,
                                    const std::vector<config::Provider>& providers);

} // namespace lol::app
