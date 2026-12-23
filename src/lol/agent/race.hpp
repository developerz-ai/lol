#pragma once

#include "lol/agent/ports.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// A race (docs/idea/05 § Races, decision 024): one brief to several models, each in a worktree of
// its own from the same commit, graded by a command that lol runs there. Here is the referee; the
// agents and git are behind Track, which the hive implements and a test fakes.
namespace lol::agent {

inline constexpr std::size_t kRaceMost = 4;
// Once one is green the others have as long again as it took, and at least this.
inline constexpr std::chrono::milliseconds kRaceGrace{std::chrono::minutes{2}};
// Several greens with a check faster than this are timed again, in turns, and the median counts:
// the first time was beside agents still at work.
inline constexpr std::chrono::milliseconds kRetimeUnder{std::chrono::seconds{20}};
inline constexpr std::size_t kRetimeRounds = 3;
// Of what an entrant says of its work, in the report.
inline constexpr std::size_t kRaceSummaryBytes = 600;

struct RaceAsk {
    std::string name;                // of the worktree: the entrants' are `<name>-1`, `<name>-2`, …
    std::vector<std::string> models; // one entrant each; the same one may be named twice
    std::string check;               // exits 0 only when the item is done
    std::string base;                // the commit they all start from
};

// Why no race starts with these; nullopt = it may.
[[nodiscard]] std::optional<std::string>
race_refusal(std::string_view name, std::size_t models, std::string_view check);

// Entrant `n`, from 0: its worktree's name. Its branch is `lol/<that>`.
[[nodiscard]] std::string race_tree(std::string_view name, std::size_t n);

// What an entrant's worktree holds against the commit it started from.
struct RaceDiff {
    int files = 0;
    int added = 0;
    int removed = 0;
    int uncommitted = 0; // files that no commit of its branch holds
    // `tests/test_csv.py −3`: a file the check names that lost lines. Its green says less.
    std::string bent{};
};

// `numstat`: `git diff --no-renames --numstat -z <base>`; `status`: `git status --porcelain -z`.
[[nodiscard]] RaceDiff
race_diff(std::string_view numstat, std::string_view status, std::string_view check);

// An entrant's worktree as its agent left it, and what the check, run there by lol, came to.
struct Grade {
    int exit = 0;
    std::chrono::milliseconds took{};
    std::string last{}; // the last line it printed
    RaceDiff diff{};

    // It passed, on work of the entrant's own, and nothing was taken out of the check.
    [[nodiscard]] bool solid() const;
};

struct Finish {
    std::size_t entrant = 0; // from 0
    std::string agent{};     // empty: its agent never began
    std::string model{};
    std::string branch{};
    std::expected<Grade, std::string> grade{std::unexpect, "no result"};
    bool stopped = false; // out of time, or the race was stopped
    std::chrono::milliseconds worked{};
    std::int64_t tokens = 0;
    std::string summary{}; // its own words

    [[nodiscard]] bool green() const { return grade && grade->exit == 0; }
};

// Best first: solid greens, the other greens, reds, those without a result. Of greens the one whose
// check is clearly faster (1.2 times and half a second), else the smaller diff.
[[nodiscard]] std::vector<Finish> ranked(std::vector<Finish> finishes);

// How long the others still have once the first is green.
[[nodiscard]] std::chrono::milliseconds grace_after(std::chrono::milliseconds first_green);

// What main reads: the outcome in one line, a row for each, their words, and what to do with it.
[[nodiscard]] std::string
race_report(const RaceAsk& ask, std::span<const Finish> finishes, bool stopped);

// How an entrant stands, for whoever watches (Observer::on_race).
struct RaceMark {
    enum class Is : std::uint8_t { racing, grading, green, red, out }; // out: no result

    Is is = Is::racing;
    std::string text{}; // green: `0.21 s`; red: `exit 1`; out: why
    // racing, once another one is green: when its time is up.
    std::optional<std::chrono::steady_clock::time_point> until{};
    std::size_t place = 0; // from 1, once the race is over
};

// Who runs the entrants. Every call comes on the race's strand.
class Track {
public:
    struct Lap {
        std::string agent;
        std::string model; // the one that did the work in the end
        bool stopped = false;
        std::chrono::milliseconds worked{};
        std::int64_t tokens = 0;
        std::string summary{};
    };

    virtual ~Track() = default;
    // Entrant `n` at work, until its agent has ended, however it did. An error: it never began.
    virtual boost::asio::awaitable<std::expected<Lap, std::string>> run(std::size_t n) = 0;
    // Ends run(n), wherever it is.
    virtual void stop(std::size_t n) = 0;
    // The check in its worktree. A cancellation of the call ends it.
    virtual boost::asio::awaitable<std::expected<Grade, std::string>> grade(std::size_t n) = 0;

    virtual void mark(std::size_t /*n*/, const RaceMark& /*mark*/) {}
};

class Race : public std::enable_shared_from_this<Race> {
public:
    using Grace = std::function<std::chrono::milliseconds(std::chrono::milliseconds)>;

    [[nodiscard]] static std::shared_ptr<Race> create(const boost::asio::any_io_executor& executor,
                                                      std::unique_ptr<Track> track,
                                                      RaceAsk ask,
                                                      Grace grace = grace_after);

    // All of it, once: as many finishes as entrants, whatever fails, best first.
    [[nodiscard]] static boost::asio::awaitable<std::vector<Finish>>
    run(std::shared_ptr<Race> self);

    // Everybody stops and nothing is graded any more; run() still returns. From any thread.
    void cancel();

    [[nodiscard]] const RaceAsk& ask() const { return ask_; }

    [[nodiscard]] bool cancelled() const { return cancelled_; }

private:
    enum class Phase : std::uint8_t { running, grading, in };

    Race(const boost::asio::any_io_executor& executor,
         std::unique_ptr<Track> track,
         RaceAsk ask,
         Grace grace);

    static boost::asio::awaitable<std::vector<Finish>> referee(std::shared_ptr<Race> self);
    static boost::asio::awaitable<Finish> enter(std::shared_ptr<Race> self, std::size_t n);
    boost::asio::awaitable<std::expected<Grade, std::string>> graded(std::size_t n);
    boost::asio::awaitable<void> time_again();
    void arrived(std::size_t n, Finish finish);
    void call_time();
    [[nodiscard]] Finish blank(std::size_t n) const;

    // All of it on the strand, but for `cancelled_`.
    boost::asio::strand<boost::asio::any_io_executor> strand_;
    std::unique_ptr<Track> track_;
    RaceAsk ask_;
    Grace grace_;
    boost::asio::steady_timer timer_; // the end of the grace period; cancelled at each arrival
    std::chrono::steady_clock::time_point began_;
    std::optional<std::chrono::steady_clock::time_point> until_;  // since the first solid green
    std::array<boost::asio::cancellation_signal, kRaceMost> cut_; // each one's grade
    std::vector<Phase> phase_;
    std::vector<Finish> finishes_;
    std::atomic<bool> cancelled_ = false;
};

} // namespace lol::agent
