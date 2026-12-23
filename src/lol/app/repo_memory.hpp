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
#include <vector>

// What lol's own runs proved of a repository, for the next one in it (07 § What lol remembers of a
// repository, decision 025). Only from what a tool reported, never from what a model wrote; each
// fact is replaced by a newer one and goes when nobody saw it for a while.
namespace lol::app {

struct RepoFact {
    enum class Kind : std::uint8_t {
        suite,   // a check that runs all of something
        test,    // a narrower one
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

// nullopt: a newer lol wrote it, which is not to be read or written over. A damaged one is empty.
[[nodiscard]] std::optional<RepoFacts> parse_facts(std::string_view json);
[[nodiscard]] std::string to_json(const RepoFacts& facts);

// `seen` on top of what is known.
void note(RepoFacts& known, const RepoFact& seen);
// Without what is too old, too much, or no longer missing.
void expire(RepoFacts& known, std::chrono::sys_seconds now, const OnPath& on_path);

// Whether lol.db may keep a command, and a later request carry it: one short line that holds no
// key and names nothing outside the repository.
[[nodiscard]] bool may_keep(std::string_view command);

// For the environment block, a line each; empty when nothing is known. What does not fit in `most`
// bytes is left out: the narrow tests first, then the slow commands, then the oldest suites.
[[nodiscard]] std::string render(const RepoFacts& facts, std::size_t most = 600);

// The row of the repository at `root`; a linked worktree has the one of its main checkout.
[[nodiscard]] std::string facts_key(const std::filesystem::path& root);

// What is known there, as render() has it. One look at lol.db.
[[nodiscard]] store::Result<std::string>
recall(store::Db& db, std::string_view key, std::chrono::sys_seconds now, const OnPath& on_path);
// Adds `seen` to the row as it is by now: another lol may have added its own meanwhile.
[[nodiscard]] store::Result<void> remember(store::Db& db,
                                           std::string_view key,
                                           std::span<const RepoFact> seen,
                                           std::chrono::sys_seconds now,
                                           const OnPath& on_path);

// Collects the facts one run proves, from its shell calls as they end. Not thread-safe.
class RepoWatch {
public:
    void ended(const EndedCall& call);

    // In the order they were seen, the last few hundred. Of a missing program nobody has looked at
    // PATH yet: remember() does.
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

    RepoFacts seen_;
    std::map<std::string, End, std::less<>> ends_; // by command: the last one on files lol read
};

} // namespace lol::app
