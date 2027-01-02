#pragma once

#include "lol/app/data_copies.hpp"
#include "lol/app/user_data.hpp"
#include "lol/store/usage.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// What a run did, however many times lol stopped on the way: its last report is about all of it
// (04-commands § /resume).
namespace lol::app {

// A file the run's agents changed, with the lines their calls reported.
struct FileChange {
    std::string path;
    int added = 0;
    int removed = 0;

    bool operator==(const FileChange&) const = default;
};

// A check the run made. What it says of the files as they are now, nobody keeps over a stop.
struct PastCheck {
    std::string command;
    int exit = 0;
    // Not empty: its line hid how it ended (`make test || true`), and `exit` is -1. Or the stop cut
    // it off (`stopped after 3m`): cut_off() makes such a one, and was_cut_off() tells it.
    std::string hidden_by{};

    bool operator==(const PastCheck&) const = default;
};

// A PR the run opened or merged in another repo than its own.
struct OtherPr {
    std::string repo; // `o/r`; of an earlier lol maybe a directory, as the shell line named it
    int number = 0;
    // open | merged | closed; or `asked to merge`, by a shell line of an earlier lol.
    std::string state{};
    std::string url{};

    bool operator==(const OtherPr&) const = default;
};

// Kept with the unfinished run (sessions.run_json).
struct SoFar {
    std::vector<FileChange> files{};    // in the order first changed
    std::vector<PastCheck> checks{};    // in the order they ran, the newest result of each
    std::vector<OtherPr> other_prs{};   // those of its own repo are in its ledger
    std::vector<std::string> unknown{}; // what its shell lines hid of PRs, a row each
    // The databases of the checkout before its first change; unset until that comes.
    std::optional<DataFiles> data{};
    std::vector<DataCopy> copies{};     // of those, from then
    std::chrono::milliseconds worked{}; // without the time it lay stopped
    // The session's last usage row before the run: what it cost is the sum of those after it.
    // Unset until it starts.
    std::optional<std::int64_t> usage_after{};
    std::int64_t subs_before = 0; // the session's tokens_subs then
    bool estimated = false;       // part of its cost is lol's own count
    bool older = false;           // a lol before v1.3 had it, which keeps none of this
    bool killed = false;          // what it did since the last save is lost

    bool operator==(const SoFar&) const = default;
};

// The run's checks: `newer` ones over those of the same command. Only the last few are kept.
void add_checks(std::vector<PastCheck>& checks, std::vector<PastCheck> newer);
// The files `more` changed too, their lines added up.
void add_files(std::vector<FileChange>& files, const std::vector<FileChange>& more);

// What `more` did, a later part of the same run, on top of `run`.
void add(SoFar& run, SoFar more);

// What the run used before the lol, or the board, that goes on with it began to count.
struct Earlier {
    std::chrono::milliseconds worked{};
    std::int64_t tokens = 0;
    std::int64_t tokens_subs = 0;
    std::optional<double> cost_usd{}; // unset beside tokens: a reply of unknown price is in them
    bool estimated = false;
    std::vector<store::UsageTotal> by_model{}; // the same tokens and cost
    std::vector<std::string> unknown{};        // what nobody knows of it, for the report
};

} // namespace lol::app
