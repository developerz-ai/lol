#pragma once

#include "lol/agent/ports.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// What the session's agents ran: every tool call as a fact, and how one reads on a row. The loop
// and the hive write and read it, the judge's evidence is made of it (evidence.hpp).
namespace lol::agent {

// One call of one agent: another agent's may have the same id.
struct CallRef {
    std::string agent{};
    std::string id{};

    bool operator==(const CallRef&) const = default;
};

// One tool call of the run and what came back: a fact the judge can hold a claim against.
struct CommandRecord {
    std::string agent;
    // Of bash; of any other tool its arguments. As it was sent; CommandLog keeps shown_call() of
    // it.
    std::string command;
    int exit_code = 0;       // of bash; of any other tool 1 = it failed
    std::uint64_t epoch = 0; // the change epoch when it started
    bool of_tree = true;     // it looked at the tree or ran on it: an edit after it → stale
    std::string tool = "bash";
    std::string output{};     // bounded (excerpt())
    std::uint64_t result = 0; // hash of what came back, without how long it took: a new fact or not
    bool earlier = false;     // from before the current request
    std::uint64_t seq = 0;    // `#n` in the evidence, set by CommandLog; 0: not logged
    std::chrono::steady_clock::time_point at{}; // when it had ended, set by CommandLog
    std::string id{};                           // CallRef::id
};

inline constexpr std::size_t kExcerptMax = 1200;

// What the judge is shown of a result: the end of what a command or an agent printed, where the
// verdict is, and the start of anything else. Without keys (config::scrubbed()).
[[nodiscard]] std::string
excerpt(std::string_view tool, std::string_view result, const config::Scrubber* known = nullptr);

// A done-when item and the call that proved it: kept for the whole run, whatever the evidence
// window shows (09 § 5), so a run of 20 PRs can still be shown to be met.
struct ProofRecord {
    std::string item{};
    CommandRecord call{};
};

// Every tool call of the session, from every agent. Keeps the newest kRecordsKept of them (a
// ring: a run of days stays bounded) and the proof records.
class CommandLog {
public:
    static constexpr std::size_t kRecordsKept = 400;

    // `known`: whose keys the command is kept without.
    void record(CommandRecord record, const config::Scrubber* known = nullptr);
    // A file edit succeeded: commands recorded before it checked an older tree.
    void note_change();
    [[nodiscard]] std::uint64_t epoch() const;
    [[nodiscard]] std::vector<CommandRecord> last(std::size_t n) const;
    // At most `n`, in order. This request's go before earlier ones, and what proves work (commands,
    // edits, agents, PRs) before what only looked, except for this request's newest looks: an
    // answer rests on them. Of each kind the newest.
    [[nodiscard]] std::vector<CommandRecord> shown(std::size_t n) const;
    [[nodiscard]] std::size_t size() const;
    // The last `web look` found no browser that runs.
    [[nodiscard]] bool no_browser() const;
    // Did a command ever go to the forge (`gh …`, `git -C dir push`)? Then there may be a PR no
    // tool knows of.
    [[nodiscard]] bool reached_forge() const;
    // Hash of what this request's calls came to, shown or not.
    [[nodiscard]] std::uint64_t facts() const;
    // What was recorded so far belongs to earlier requests of the session.
    void begin_request();
    // The change epoch when the current request began: a read of it with a later one came after a
    // change.
    [[nodiscard]] std::uint64_t began() const;
    // How many of the records are from before the current request.
    [[nodiscard]] std::size_t earlier() const;
    // The call `#seq` proved `item`: kept until another call proves it. `not_kept` when that call
    // has left the ring, or never was.
    enum class Proved : std::uint8_t { not_kept, again, first };
    Proved prove(const std::string& item, std::uint64_t seq);
    // In the order the items were proved.
    [[nodiscard]] std::vector<ProofRecord> proofs() const;
    // A new done-when list: proofs of items no longer on it go.
    void keep_proofs_of(const std::vector<std::string>& items);

private:
    mutable std::mutex mu_;
    std::deque<CommandRecord> records_; // the newest kRecordsKept
    std::size_t dropped_ = 0;           // records that left the ring
    std::set<std::uint64_t> facts_;     // of this request's records
    std::size_t earlier_ = 0;           // absolute: records before the current request
    std::uint64_t epoch_ = 0;
    std::uint64_t began_ = 0; // epoch_ at begin_request()
    bool forge_ = false;
    std::vector<ProofRecord> proofs_;
};

// `exit=<n> (…)` → n, the bash tool's result head (contracts § 3); nullopt for anything else
// (a background task id, an error before the command ran).
[[nodiscard]] std::optional<int> bash_exit_code(std::string_view result);

// How a call is written on one row, for the judge. Line breaks and tabs shown escaped.
[[nodiscard]] std::string one_line(std::string_view command);
// A text past `max` without its middle, cut where words end.
[[nodiscard]] std::string middle_cut(std::string text, std::size_t max);
inline constexpr std::size_t kArgsMax = 300;
// The most a row shows of a call of `tool`.
[[nodiscard]] std::size_t command_max(std::string_view tool);
// A recorded call on its row. The text of a long `write` or `edit` is left out whole: a piece of it
// reads like a file that lacks the rest, and Evidence::change shows what it came to. So is that of
// a .env file, however short: the judge may be another provider than the one that saw it. The rest
// is without keys, but asked for with the command as it was sent: the arguments of a call are no
// JSON any more once one is taken out of them.
[[nodiscard]] std::string shown_call(std::string_view tool,
                                     const std::string& command,
                                     const config::Scrubber* known = nullptr);

// Hash of what `calls` came to, their order left out: running the same failing checks again in turn
// is no new evidence.
[[nodiscard]] std::uint64_t facts_of(const std::vector<CommandRecord>& calls);

} // namespace lol::agent
