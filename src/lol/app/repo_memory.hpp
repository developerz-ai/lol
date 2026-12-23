#pragma once

#include "lol/app/ended_call.hpp"
#include "lol/store/db.hpp"
#include "lol/store/error.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What lol's own runs proved of a repository, for the next one in it (07 § What lol remembers of a
// repository, decision 024). Only from what a tool reported, never from what a model wrote; each
// fact is replaced by a newer one and goes when nobody saw it for a while.
namespace lol::app {

struct RepoFact {
    enum class Kind : std::uint8_t {
        suite,   // a check that runs all of something
        test,    // a narrower one, only when it is flaky
        slow,    // no check, and it took a minute or more
        missing, // a program somebody asked for that is not on PATH
    };

    Kind kind = Kind::suite;
    std::string name;                 // the command from the repository's root; the program
    std::optional<int> exit{};        // unset: the line hid it
    std::chrono::milliseconds took{}; // alone on its line, a check when green; 0: nobody knows
    std::chrono::sys_seconds last{};
    int greens = 0; // in a row, up to the last run
    // When it last ended both ways on the same files with nothing in between; the epoch: never.
    std::chrono::sys_seconds both_ways{};

    bool operator==(const RepoFact&) const = default;
};

// The last one seen is the last.
using RepoFacts = std::vector<RepoFact>;

// Whether a program is on PATH now.
using OnPath = std::function<bool(std::string_view program)>;

[[nodiscard]] inline std::chrono::sys_seconds this_second() {
    return std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
}

// nullopt: a newer lol wrote it, which is not to be read or written over. A damaged one is empty.
[[nodiscard]] std::optional<RepoFacts> parse_facts(std::string_view json);
[[nodiscard]] std::string to_json(const RepoFacts& facts);

// `seen` on top of what is known.
void note(RepoFacts& known, const RepoFact& seen);
// Without what is too old or too much.
void expire(RepoFacts& known, std::chrono::sys_seconds now);

// Whether lol.db may keep a command, and a later request carry it: one short line that holds no
// key and names nothing outside the repository.
[[nodiscard]] bool may_keep(std::string_view command);

// For the environment block, one line of `most` bytes at most; empty when nothing is known. What
// does not fit is left out: the narrow tests first, then the slow commands, then the oldest suites.
[[nodiscard]] std::string render(const RepoFacts& facts, std::size_t most = 600);

// The row of the repository at `root`; a linked worktree has the one of its main checkout.
[[nodiscard]] std::string facts_key(const std::filesystem::path& root);

[[nodiscard]] bool on_path(std::string_view program);

// What is known there, as render() has it, without the programs that are on PATH by now. One look
// at lol.db.
[[nodiscard]] store::Result<std::string> recall(store::Db& db,
                                                std::string_view key,
                                                std::chrono::sys_seconds now = this_second(),
                                                const OnPath& on_path = app::on_path);
// Adds `seen` to the row as it is by now: another lol may have added its own meanwhile.
[[nodiscard]] store::Result<void> remember(store::Db& db,
                                           std::string_view key,
                                           std::span<const RepoFact> seen,
                                           std::chrono::sys_seconds now = this_second());

// Collects the facts one run proves, from its shell calls as they end. Not thread-safe.
class RepoWatch {
public:
    explicit RepoWatch(OnPath on_path = app::on_path) : on_path_(std::move(on_path)) {}

    void ended(const EndedCall& call);

    // In the order they were seen, the last few hundred.
    [[nodiscard]] const RepoFacts& seen() const { return seen_; }

private:
    // How a check ended, and on which files.
    struct End {
        bool green = false;
        TreePrint files{};
        std::uint64_t as_of = 0; // CheckList::Ran::as_of
    };

    void check(const EndedCall& call, const CheckFact& check, const CheckList::Ran& ran);
    void add(RepoFact fact);

    OnPath on_path_;
    RepoFacts seen_;
    std::map<std::string, End, std::less<>> ends_; // by command: the last one on files lol read
};

} // namespace lol::app
