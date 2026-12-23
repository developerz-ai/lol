#include "lol/agent/race.hpp"

#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/bind_executor.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <exception>
#include <format>
#include <iterator>
#include <ranges>
#include <utility>

namespace lol::agent {

namespace asio = boost::asio;

using std::chrono::milliseconds;

namespace {

// Longer than any name lol gives a branch for, with room for `-4`.
constexpr std::size_t kNameMost = 60;

// Half a second is what a start of the same program varies by; a fifth, what a busy machine adds.
constexpr double kFaster = 1.2;
constexpr milliseconds kFasterBy{500};

int number(std::string_view text) {
    int n = 0;
    (void)std::from_chars(text.data(), text.data() + text.size(), n); // `-` for a binary file: 0
    return n;
}

std::string counted(std::size_t n, std::string_view one) {
    return std::format("{} {}{}", n, one, n == 1 ? "" : "s");
}

std::string time_text(milliseconds t) {
    const auto ms = t.count();
    if (ms < 10'000) {
        return std::format("{:.2f} s", static_cast<double>(ms) / 1000.0);
    }
    if (ms < 60'000) {
        return std::format("{} s", ms / 1000);
    }
    return std::format("{}m{:02}s", ms / 60'000, ms / 1000 % 60);
}

std::string tokens_text(std::int64_t n) {
    return n < 1000 ? std::format("{} tok", n) : std::format("{}k tok", (n + 500) / 1000);
}

std::string_view last_part(std::string_view ref) {
    return ref.substr(ref.rfind('/') + 1); // npos + 1 is 0: all of it
}

// The words of `check` that may name a path: `tests/test_csv.py::test_quotes` → without the test.
std::vector<std::string_view> paths_in(std::string_view check) {
    std::vector<std::string_view> out;
    while (!check.empty()) {
        auto word = trim_chars(next_piece(check, ' '), "\"'();&|\t\r\n");
        word = word.substr(0, word.find("::"));
        if (word.starts_with("./")) {
            word.remove_prefix(2);
        }
        while (word.ends_with('/')) {
            word.remove_suffix(1);
        }
        if (!word.empty() && word != "." && !word.starts_with('-')) {
            out.push_back(word);
        }
    }
    return out;
}

bool names(std::span<const std::string_view> words, std::string_view path) {
    return std::ranges::any_of(words, [path](std::string_view word) {
        return path == word ||
               (path.starts_with(word) && path.substr(word.size()).starts_with('/'));
    });
}

bool changed_nothing(const RaceDiff& d) {
    return d.files == 0 && d.uncommitted == 0;
}

int size_of(const RaceDiff& d) {
    return d.added + d.removed;
}

// Which of the four groups of the table it is in.
int group(const Finish& f) {
    if (!f.grade) {
        return 3;
    }
    if (f.grade->exit != 0) {
        return 2;
    }
    return f.grade->solid() && f.grade->diff.uncommitted == 0 ? 0 : 1;
}

// Greens of one group in order. Being clearly faster is no order by itself (1.0, 1.15, 1.3), so
// the best is picked again and again: of those not clearly slower than the fastest, the smallest.
void order_greens(std::span<Finish> greens) {
    for (auto left = greens; left.size() > 1; left = left.subspan(1)) {
        const auto fastest = std::ranges::min(
            left | std::views::transform([](const Finish& f) { return f.grade->took; }));
        const auto as_fast = [fastest](const Finish& f) {
            return static_cast<double>(f.grade->took.count()) <
                       static_cast<double>(fastest.count()) * kFaster ||
                   f.grade->took - fastest < kFasterBy;
        };
        auto best = std::ranges::find_if(left, as_fast);
        for (auto it = std::next(best); it != left.end(); ++it) {
            if (as_fast(*it) && size_of(it->grade->diff) < size_of(best->grade->diff)) {
                best = it;
            }
        }
        std::rotate(left.begin(), best, std::next(best)); // the others keep their order
    }
}

std::string result_text(const Finish& f) {
    if (!f.grade) {
        return std::format("no result: {}", f.grade.error());
    }
    const auto& g = *f.grade;
    if (g.exit != 0) {
        return std::format("red    exit {}{}{}", g.exit, g.last.empty() ? "" : ": ", g.last);
    }
    const auto& d = g.diff;
    auto out = std::format("green  {}", time_text(g.took));
    out += changed_nothing(d)
               ? std::string("  without a change: this check was green before anybody worked")
               : std::format("  +{} −{} in {}",
                             d.added,
                             d.removed,
                             counted(static_cast<std::size_t>(d.files), "file"));
    return out;
}

std::string notes_text(const Finish& f, std::string_view tree) {
    std::string out;
    if (f.grade) {
        const auto& d = f.grade->diff;
        if (d.uncommitted > 0) {
            out += std::format("; {} not committed, only in .claude/worktrees/{}",
                               counted(static_cast<std::size_t>(d.uncommitted), "file"),
                               tree);
        }
        if (!d.bent.empty()) {
            out += std::format("; it took lines out of what the check runs: {}", d.bent);
        }
    }
    if (f.stopped) {
        out += "; stopped before it said it was done";
    }
    return out;
}

RaceMark mark_of(const Finish& f) {
    if (!f.grade) {
        return {.is = RaceMark::Is::out, .text = f.grade.error()};
    }
    if (f.grade->exit != 0) {
        return {.is = RaceMark::Is::red, .text = std::format("exit {}", f.grade->exit)};
    }
    return {.is = RaceMark::Is::green, .text = time_text(f.grade->took)};
}

std::string what(const std::exception_ptr& failure) {
    try {
        std::rethrow_exception(failure);
    } catch (const std::exception& e) {
        return e.what();
    } catch (...) {
        return "unknown error";
    }
}

} // namespace

std::optional<std::string>
race_refusal(std::string_view name, std::size_t models, std::string_view check) {
    if (name.empty()) {
        return "several models race: give a worktree name and a check (the command that exits 0 "
               "only when the item is done), or name one model";
    }
    const bool plain = std::ranges::all_of(name, [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '.' || c == '_' || c == '-';
    });
    if (!plain || name.size() > kNameMost || name.starts_with('.') || name.starts_with('-') ||
        name.contains("..")) {
        return std::format("a race's worktree name is one word of letters, digits, '.', '_' and "
                           "'-', at most {} long: each branch is named after it",
                           kNameMost);
    }
    if (trim_chars(check, " \t\r\n").empty()) {
        return "a race needs a check: the one command that exits 0 only when the item is done. lol "
               "runs it in each worktree, and it decides. With none that can tell, give the item "
               "to one model";
    }
    if (models > kRaceMost) {
        return std::format(
            "a race takes at most {} models, one attempt each: {} were named", kRaceMost, models);
    }
    return std::nullopt;
}

std::string race_tree(std::string_view name, std::size_t n) {
    return std::format("{}-{}", name, n + 1);
}

RaceDiff race_diff(std::string_view numstat, std::string_view status, std::string_view check) {
    RaceDiff out;
    const auto checked = paths_in(check);
    int most = 0;
    while (!numstat.empty()) { // `<added>\t<removed>\t<path>\0`
        auto record = next_piece(numstat, '\0');
        const auto added = number(next_piece(record, '\t'));
        const auto removed = number(next_piece(record, '\t'));
        if (record.empty()) {
            continue;
        }
        ++out.files;
        out.added += added;
        out.removed += removed;
        if (removed > most && names(checked, record)) {
            most = removed;
            out.bent = std::format("{} −{}", record, removed);
        }
    }
    while (!status.empty()) { // `XY <path>\0`, and the old path of a rename in one of its own
        const auto record = next_piece(status, '\0');
        if (record.size() < 4) {
            continue;
        }
        ++out.uncommitted;
        if (record.front() == 'R' || record.front() == 'C') {
            (void)next_piece(status, '\0');
        }
    }
    return out;
}

bool Grade::solid() const {
    return exit == 0 && !changed_nothing(diff) && diff.bent.empty();
}

std::vector<Finish> ranked(std::vector<Finish> finishes) {
    std::ranges::stable_sort(finishes, {}, group);
    for (auto rest = std::span(finishes); !rest.empty() && rest.front().green();) {
        const auto end = std::ranges::find_if(
            rest, [first = group(rest.front())](const Finish& f) { return group(f) != first; });
        const auto same = static_cast<std::size_t>(end - rest.begin());
        order_greens(rest.first(same));
        rest = rest.subspan(same);
    }
    return finishes;
}

milliseconds grace_after(milliseconds first_green) {
    return std::max(first_green, kRaceGrace);
}

std::string race_report(const RaceAsk& ask, std::span<const Finish> finishes, bool stopped) {
    const auto greens = static_cast<std::size_t>(std::ranges::count_if(finishes, &Finish::green));
    const auto* first = greens > 0 ? &finishes.front() : nullptr;
    auto out = std::format("race {}: ", ask.name);
    if (first != nullptr) {
        out += std::format("{} ({}) is ahead, {} of {} green",
                           first->branch,
                           last_part(first->model),
                           greens,
                           finishes.size());
    } else {
        out += stopped ? "stopped, nothing graded" : "none is green";
    }
    out += std::format(
        ".\nFrom {}, check `{}`, run by lol in each worktree:", ask.base.substr(0, 7), ask.check);
    std::size_t branch = 0;
    std::size_t model = 0;
    for (const auto& f : finishes) {
        branch = std::max(branch, f.branch.size());
        model = std::max(model, last_part(f.model).size());
    }
    for (std::size_t i = 0; i < finishes.size(); ++i) {
        const auto& f = finishes[i];
        out += std::format("\n{}. {:<{}}  {:<{}}  {}",
                           i + 1,
                           f.branch,
                           branch,
                           last_part(f.model),
                           model,
                           result_text(f));
        if (!f.agent.empty()) {
            out += std::format("  {}  {}", time_text(f.worked), tokens_text(f.tokens));
        }
        out += notes_text(f, race_tree(ask.name, f.entrant));
    }
    if (first != nullptr) {
        out +=
            std::format("\nRead each green diff (`git diff {} {}`). Where two behave differently "
                        "on one input, one is wrong. Take one with `git merge --squash "
                        "<branch>`, and run the check here.",
                        ask.base.substr(0, 7),
                        first->branch);
    } else if (!stopped) {
        out += "\nWhat stopped all of them is the finding: change the item before another race.";
    }
    for (const auto& f : finishes) {
        if (!f.summary.empty()) {
            out += std::format("\n\n{} says:\n{}", f.agent, f.summary);
        }
    }
    return out;
}

std::shared_ptr<Race> Race::create(const asio::any_io_executor& executor,
                                   std::unique_ptr<Track> track,
                                   RaceAsk ask,
                                   Grace grace) {
    return std::shared_ptr<Race>(
        new Race(executor, std::move(track), std::move(ask), std::move(grace)));
}

Race::Race(const asio::any_io_executor& executor,
           std::unique_ptr<Track> track,
           RaceAsk ask,
           Grace grace)
    : strand_(asio::make_strand(executor))
    , track_(std::move(track))
    , ask_(std::move(ask))
    , grace_(std::move(grace))
    , timer_(strand_)
    , phase_(ask_.models.size(), Phase::running) {
    for (std::size_t n = 0; n < ask_.models.size(); ++n) {
        finishes_.push_back(blank(n));
    }
}

Finish Race::blank(std::size_t n) const {
    return {.entrant = n, .model = ask_.models[n], .branch = "lol/" + race_tree(ask_.name, n)};
}

asio::awaitable<std::vector<Finish>> Race::run(std::shared_ptr<Race> self) {
    const auto strand = self->strand_;
    co_return co_await asio::co_spawn(strand, referee(std::move(self)), asio::use_awaitable);
}

void Race::cancel() {
    cancelled_ = true;
    asio::post(strand_, [self = shared_from_this()] {
        for (std::size_t n = 0; n < self->phase_.size(); ++n) {
            if (self->phase_[n] == Phase::running) {
                self->track_->stop(n);
            }
            self->cut_.at(n).emit(asio::cancellation_type::terminal); // its grade, a second one too
        }
    });
}

asio::awaitable<std::vector<Finish>> Race::referee(std::shared_ptr<Race> self) {
    self->began_ = std::chrono::steady_clock::now();
    for (std::size_t n = 0; n < self->phase_.size(); ++n) {
        // The handler runs once for each, whether it came back or threw: as many arrive as began.
        asio::co_spawn(
            self->strand_,
            enter(self, n),
            asio::bind_executor(
                self->strand_, [self, n](const std::exception_ptr& failure, Finish finish) {
                    if (failure) {
                        finish = self->blank(n);
                        finish.grade =
                            std::unexpected(std::format("failed inside lol: {}", what(failure)));
                    }
                    self->arrived(n, std::move(finish));
                }));
    }
    const auto all_in = [&self] {
        return std::ranges::all_of(self->phase_, [](Phase p) { return p == Phase::in; });
    };
    for (bool called = false; !all_in();) {
        self->timer_.expires_at(
            called || !self->until_ ? std::chrono::steady_clock::time_point::max() : *self->until_);
        (void)co_await self->timer_.async_wait(asio::as_tuple(asio::use_awaitable));
        if (!called && self->until_ && std::chrono::steady_clock::now() >= *self->until_) {
            called = true;
            self->call_time();
        }
    }
    co_await self->time_again();
    auto out = ranked(std::move(self->finishes_));
    for (std::size_t i = 0; i < out.size(); ++i) {
        auto mark = mark_of(out[i]);
        mark.place = i + 1;
        self->track_->mark(out[i].entrant, mark);
    }
    co_return out;
}

// The time is up: who still works ends. One that is graded already has its result soon.
void Race::call_time() {
    for (std::size_t n = 0; n < phase_.size(); ++n) {
        if (phase_[n] == Phase::running) {
            track_->stop(n);
        }
    }
}

asio::awaitable<Finish> Race::enter(std::shared_ptr<Race> self, std::size_t n) {
    auto finish = self->blank(n);
    constexpr std::string_view kStopped = "the race was stopped";
    if (self->cancelled_) {
        finish.stopped = true;
        finish.grade = std::unexpected(std::string(kStopped));
        co_return finish;
    }
    auto lap = co_await self->track_->run(n);
    if (!lap) {
        finish.grade = std::unexpected(std::move(lap.error()));
        co_return finish;
    }
    finish.agent = std::move(lap->agent);
    finish.model = std::move(lap->model);
    finish.stopped = lap->stopped;
    finish.worked = lap->worked;
    finish.tokens = lap->tokens;
    finish.summary = utf8_prefix(lap->summary, kRaceSummaryBytes);
    if (self->cancelled_) {
        finish.grade = std::unexpected(std::string(kStopped));
        co_return finish;
    }
    self->phase_[n] = Phase::grading;
    self->track_->mark(n, {.is = RaceMark::Is::grading});
    finish.grade = co_await self->graded(n);
    co_return finish;
}

asio::awaitable<std::expected<Grade, std::string>> Race::graded(std::size_t n) {
    auto [failure, grade] = co_await asio::co_spawn(
        strand_,
        track_->grade(n),
        asio::bind_cancellation_slot(cut_.at(n).slot(), asio::as_tuple(asio::use_awaitable)));
    if (failure) {
        co_return std::unexpected(cancelled_
                                      ? std::string("the race was stopped before it was graded")
                                      : std::format("not graded: {}", what(failure)));
    }
    co_return std::move(grade);
}

void Race::arrived(std::size_t n, Finish finish) {
    phase_[n] = Phase::in;
    // A green that proves something starts the clock, and only the first.
    const bool first = !until_ && finish.grade && finish.grade->solid();
    if (first) {
        const auto now = std::chrono::steady_clock::now();
        until_ = now + grace_(std::chrono::duration_cast<milliseconds>(now - began_));
    }
    track_->mark(n, mark_of(finish));
    finishes_[n] = std::move(finish);
    for (std::size_t other = 0; first && other < phase_.size(); ++other) {
        if (phase_[other] == Phase::running) {
            track_->mark(other, {.is = RaceMark::Is::racing, .until = until_});
        }
    }
    timer_.cancel();
}

asio::awaitable<void> Race::time_again() {
    std::vector<std::size_t> greens;
    for (std::size_t n = 0; n < finishes_.size(); ++n) {
        if (finishes_[n].green()) {
            greens.push_back(n);
        }
    }
    if (greens.size() < 2 || std::ranges::any_of(greens, [this](std::size_t n) {
            return finishes_[n].grade->took >= kRetimeUnder;
        })) {
        co_return;
    }
    std::vector<std::vector<milliseconds>> times(finishes_.size());
    for (std::size_t round = 0; round < kRetimeRounds; ++round) {
        for (const auto n : greens) { // in turns: a slow minute of the machine is everybody's
            if (cancelled_ || !finishes_[n].green()) {
                continue;
            }
            auto again = co_await graded(n);
            if (!again) {
                continue; // what it came to before stands
            }
            if (again->exit != 0) {
                again->last = std::format("green once, then red. {}", again->last);
                finishes_[n].grade = std::move(*again);
                continue;
            }
            times[n].push_back(again->took);
        }
    }
    for (const auto n : greens) {
        auto& all = times[n];
        if (finishes_[n].green() && !all.empty()) {
            std::ranges::sort(all);
            finishes_[n].grade->took = all[all.size() / 2];
        }
    }
}

} // namespace lol::agent
