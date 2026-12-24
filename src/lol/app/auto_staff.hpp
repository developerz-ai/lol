#pragma once

#include "lol/agent/staffing.hpp"
#include "lol/app/list_refresher.hpp"
#include "lol/app/model_hub.hpp"
#include "lol/config/config.hpp"
#include "lol/config/env.hpp"
#include "lol/provider/seams.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/value.hpp>

#include <chrono>
#include <optional>
#include <string>
#include <vector>

// The facts behind auto staff: what the main model's profile serves, and Epoch's score index.
// The rules are agent::pick_staff().
namespace lol::app {

// On by default (owner, 2026-12-20): main stays the user's pick, the plan goes to the strongest
// model of its profile, workers to a cheap capable one (agent::pick_staff). LOL_AUTO_STAFF=0
// keeps every role on main.
[[nodiscard]] inline bool auto_staff_on(const config::EnvLookup& env) {
    return env("LOL_AUTO_STAFF") != "0";
}

struct AutoStaffDeps {
    ModelHub& hub; // its providers are the configured ones
    provider::Transport& transport;
    provider::KvCache& cache;
    const provider::Clock& clock;
    ListRefresher& refresher;
    // How long a first use waits for each provider's list, all asked at once, and for the scores.
    std::chrono::milliseconds first_use{std::chrono::seconds{5}};
};

class AutoStaff {
public:
    explicit AutoStaff(AutoStaffDeps deps) : deps_(deps) {}

    // Cached facts answer at once, however old, and are asked for again in the background. Only a
    // first use waits for the network, a few seconds at most, and what does not come in time is
    // left out: a provider's list, or the scores. With too little to choose from the answer is
    // "main does it all", and the log says why; an Esc ends in that answer at once.
    [[nodiscard]] boost::asio::awaitable<agent::StaffPicks> pick(std::string main_ref);
    // How capable the models are; nullopt when nobody can tell now. A cached copy answers at once.
    [[nodiscard]] boost::asio::awaitable<std::optional<provider::ScoreIndex>> scores();

private:
    // One provider's models; none when it lists nothing in time.
    [[nodiscard]] boost::asio::awaitable<std::vector<provider::ModelInfo>>
    listed(std::string provider);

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
