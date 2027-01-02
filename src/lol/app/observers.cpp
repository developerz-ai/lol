#include "lol/app/observers.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/app/redact.hpp"
#include "lol/os/process.hpp"
#include "lol/tools/heavy.hpp"
#include "lol/ui/format.hpp"
#include "lol/ui/text.hpp"

#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <boost/json/value.hpp>
#include <climits>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <ctime>
#include <filesystem>
#include <format>
#include <functional>
#include <mutex>
#include <utility>
#include <vector>

namespace lol::app {

namespace {

// Who a `usage` event names when no agent's reply was bought: a summary, a page read for the web
// tool, a reply cut off.
constexpr std::string_view kOwn = "lol";

std::string model_ref(const provider::UsageRecord& record) {
    return record.provider + "/" + record.model;
}

} // namespace

std::string Fanout::clean(std::string_view text) const {
    const auto* scrubber = scrubber_.load();
    return scrubber == nullptr ? std::string{text} : scrub_text(*scrubber, text);
}

void Fanout::send_text(std::string_view agent, std::string_view text) {
    if (text.empty()) {
        return;
    }
    for (auto* s : sinks_) {
        s->on_text(agent, text);
    }
}

void Fanout::finish_text(std::string_view agent) {
    std::string rest;
    {
        const std::scoped_lock lock(mutex_);
        const auto it = held_.find(agent);
        if (it == held_.end()) {
            return;
        }
        rest =
            it->second.keys.push(ui::text::strip_ansi(it->second.code)) + it->second.keys.finish();
        held_.erase(it);
    }
    send_text(agent, rest);
}

void Fanout::on_text(std::string_view agent, std::string_view delta) {
    if (scrubber_ == nullptr) {
        send_text(agent, delta);
        return;
    }
    std::string ready;
    {
        const std::scoped_lock lock(mutex_);
        auto it = held_.find(agent);
        if (it == held_.end()) {
            it = held_.emplace(std::string{agent}, Held{config::ScrubStream{*scrubber_.load()}, {}})
                     .first;
        }
        // Escape codes out first: one inside a key hides it. One still arriving waits.
        auto& [keys, code] = it->second;
        code += delta;
        const auto whole = ui::text::open_escape(code);
        ready = keys.push(ui::text::strip_ansi(std::string_view{code}.substr(0, whole)));
        code.erase(0, whole);
    }
    send_text(agent, ready);
}

void Fanout::on_lines_below(std::string_view text) {
    finish_text("main"); // they come whole, under what it said
    const auto shown = clean(ui::text::strip_ansi(text));
    for (auto* s : sinks_) {
        s->on_lines_below(shown);
    }
}

void Fanout::on_tool(std::string_view agent, const provider::ToolCall& call) {
    finish_text(agent);
    auto shown = call;
    if (scrubber_ != nullptr) {
        scrub_args(shown, [this](std::string_view s) { return clean(s); });
    }
    for (auto* s : sinks_) {
        s->on_tool(agent, shown);
    }
}

void Fanout::on_tool_result(std::string_view agent, const provider::ToolResult& result) {
    finish_text(agent);
    auto shown = result;
    shown.content = clean(result.content);
    for (auto* s : sinks_) {
        s->on_tool_result(agent, shown);
    }
}

void Fanout::on_agent(std::string_view name,
                      std::string_view role,
                      agent::AgentPhase state,
                      std::string_view model,
                      const std::vector<std::string>& files) {
    if (state != agent::AgentPhase::start) {
        finish_text(name); // a reply that failed reports no usage
    }
    for (auto* s : sinks_) {
        s->on_agent(name, role, state, model, files);
    }
}

void Fanout::on_usage(std::string_view agent,
                      std::string_view model,
                      const provider::Usage& usage) {
    finish_text(agent); // the reply is complete
    for (auto* s : sinks_) {
        s->on_usage(agent, model, usage);
    }
}

void Fanout::on_judge(const agent::Verdict& verdict) {
    finish_text("main"); // the judged agent; workers may be mid-reply
    auto shown = verdict;
    for (auto& gap : shown.gaps) {
        gap = clean(gap);
    }
    for (auto* s : sinks_) {
        s->on_judge(shown);
    }
}

void Fanout::on_mail(std::string_view from, std::string_view to, std::string_view text) {
    const auto shown = clean(text);
    for (auto* s : sinks_) {
        s->on_mail(from, to, shown);
    }
}

void Fanout::on_compact(std::string_view agent, std::int64_t before, std::int64_t after) {
    for (auto* s : sinks_) {
        s->on_compact(agent, before, after);
    }
}

void Fanout::on_park(const provider::Park& park) {
    // A gateway's words: whoever named an account there may have named it by its key.
    const provider::Park shown{.until = park.until,
                               .model = clean(park.model),
                               .stand_in = clean(park.stand_in),
                               .accounts = clean(park.accounts)};
    for (auto* s : sinks_) {
        s->on_park(shown);
    }
}

void Fanout::on_unpark() {
    for (auto* s : sinks_) {
        s->on_unpark();
    }
}

void Fanout::on_wait(std::string_view provider,
                     std::chrono::system_clock::time_point since,
                     std::string_view why) {
    const auto shown = clean(why);
    for (auto* s : sinks_) {
        s->on_wait(provider, since, shown);
    }
}

void Fanout::on_wait_over(std::string_view provider, bool answered) {
    for (auto* s : sinks_) {
        s->on_wait_over(provider, answered);
    }
}

void Fanout::on_queue(std::string_view agent,
                      std::string_view command,
                      const tools::HeavyWait& wait,
                      bool waits) {
    const auto shown = clean(command);
    const tools::HeavyWait holds{
        .holder = clean(wait.holder), .repo = clean(wait.repo), .ahead = wait.ahead};
    for (auto* s : sinks_) {
        s->on_queue(agent, shown, holds, waits);
    }
}

void Fanout::on_judging(std::string_view model) {
    for (auto* s : sinks_) {
        s->on_judging(model);
    }
}

void Fanout::on_ask(std::string_view agent, std::string_view model) {
    for (auto* s : sinks_) {
        s->on_ask(agent, model);
    }
}

void Fanout::on_restart(std::string_view agent) {
    finish_text(agent);
    for (auto* s : sinks_) {
        s->on_restart(agent);
    }
}

void Fanout::on_notice(std::string_view text) {
    notice_except(nullptr, text);
}

void Fanout::notice_except(const agent::Observer* one, std::string_view text) {
    const auto shown = clean(text);
    for (auto* s : sinks_) {
        if (s != one) {
            s->on_notice(shown);
        }
    }
}

Ledger::Ledger(std::optional<double> max_cost_usd,
               OverBudget over_budget,
               Record record,
               Parked parked)
    : max_cost_usd_(max_cost_usd)
    , over_budget_(std::move(over_budget))
    , record_(std::move(record))
    , parked_(std::move(parked)) {
}

void Ledger::add(Totals& totals, bool& unpriced, const provider::UsageRecord& record) {
    const auto& u = record.usage;
    totals.tokens += u.in + u.out + u.cache_read + u.cache_write;
    totals.estimated = totals.estimated || record.estimated;
    unpriced = unpriced || !record.cost_usd;
    totals.cost_usd =
        unpriced ? std::nullopt
                 : std::optional{totals.cost_usd.value_or(0) + record.cost_usd.value_or(0)};
}

void Ledger::tell(Record heard) {
    const std::scoped_lock lock(mutex_);
    heard_ = std::move(heard);
}

void Ledger::begin_run(std::span<const store::UsageTotal> earlier, bool estimated) {
    const std::scoped_lock lock(mutex_);
    run_.clear();
    failovers_ = 0;
    for (const auto& used : earlier) {
        // The same model of two providers is two of these, and one here.
        add(run_[used.model].totals,
            run_[used.model].unpriced,
            {.usage = {.in = used.tokens.in,
                       .out = used.tokens.out,
                       .cache_read = used.tokens.cached},
             .cost_usd = used.cost_usd,
             .estimated = estimated});
    }
}

bool Ledger::run_estimated() const {
    const std::scoped_lock lock(mutex_);
    return std::ranges::any_of(run_, [](const auto& m) { return m.second.totals.estimated; });
}

std::string Ledger::by_model() const {
    std::vector<std::pair<std::string, Totals>> models;
    std::size_t failovers = 0;
    {
        const std::scoped_lock lock(mutex_);
        for (const auto& [id, m] : run_) {
            models.emplace_back(id.substr(id.rfind('/') + 1), m.totals);
        }
        failovers = failovers_;
    }
    if (models.size() < 2 && failovers == 0) {
        return {};
    }
    std::ranges::stable_sort(models, std::ranges::greater{}, [](const auto& m) {
        return m.second.cost_usd.value_or(0);
    });
    std::string out;
    for (const auto& [name, spent] : models) {
        out += std::format(
            "{}{} {}",
            out.empty() ? "models: " : " · ",
            name,
            spent.cost_usd ? (spent.estimated ? "~" : "") + ui::show::money(*spent.cost_usd)
                           : ui::show::tokens(static_cast<std::uint64_t>(spent.tokens)) + " tok");
    }
    if (failovers > 0) {
        out += std::format("{}{} failover{}",
                           out.empty() ? "models: " : " · ",
                           failovers,
                           failovers == 1 ? "" : "s");
    }
    return out;
}

void Ledger::on_usage(const provider::UsageRecord& record) {
    double spent = 0;
    Record heard;
    {
        const std::scoped_lock lock(mutex_);
        add(totals_, unpriced_, record);
        auto& model = run_[record.model];
        add(model.totals, model.unpriced, record);
        ceiling_usd_ += record.ceiling_usd.value_or(0);
        spent = ceiling_usd_;
        heard = heard_;
    }
    if (record_) {
        record_(record);
    }
    if (heard) {
        heard(record);
    }
    if (max_cost_usd_ && spent >= *max_cost_usd_ && !tripped_.exchange(true) && over_budget_) {
        over_budget_(spent);
    }
}

void Ledger::on_park(const provider::Park& park) {
    {
        // A reset given as "in 300 s" moves a little with every agent that asks.
        constexpr auto kSame = std::chrono::minutes{1};
        const std::scoped_lock lock(mutex_);
        const auto [known, first] = parked_until_.try_emplace(park.model, park.until);
        if (!first && park.until < known->second + kSame && park.until > known->second - kSame) {
            return;
        }
        known->second = park.until;
    }
    if (parked_) {
        parked_(park);
    }
}

void Ledger::unpark() {
    const std::scoped_lock lock(mutex_);
    parked_until_.clear();
}

// The screen hears of it from the hub, which knows the screen; here it is counted for the run.
void Ledger::on_failover(const provider::Error& /*error*/, const provider::Target& /*next*/) {
    const std::scoped_lock lock(mutex_);
    ++failovers_;
}

Ledger::Totals operator+(const Ledger::Totals& a, const Ledger::Totals& b) {
    const bool priced = (a.tokens == 0 || a.cost_usd) && (b.tokens == 0 || b.cost_usd);
    return {.tokens = a.tokens + b.tokens,
            .cost_usd = priced && (a.cost_usd || b.cost_usd)
                            ? std::optional{a.cost_usd.value_or(0) + b.cost_usd.value_or(0)}
                            : std::nullopt,
            .estimated = a.estimated || b.estimated};
}

void Ledger::resume(Totals before) {
    const std::scoped_lock lock(mutex_);
    before_ = before;
}

Ledger::Totals Ledger::totals() const {
    const std::scoped_lock lock(mutex_);
    return totals_;
}

Ledger::Totals Ledger::session() const {
    const std::scoped_lock lock(mutex_);
    return before_ + totals_;
}

std::optional<double> Ledger::left_usd() const {
    const std::scoped_lock lock(mutex_);
    return max_cost_usd_.transform([this](double cap) { return cap - ceiling_usd_; });
}

void JsonObserver::on_text(std::string_view agent, std::string_view delta) {
    const std::scoped_lock lock(mutex_);
    events_.text(agent, delta);
}

void JsonObserver::on_tool(std::string_view agent, const provider::ToolCall& call) {
    const std::scoped_lock lock(mutex_);
    events_.tool(agent, call.id, call.name, boost::json::value(call.args));
}

void JsonObserver::on_tool_result(std::string_view agent, const provider::ToolResult& result) {
    const std::scoped_lock lock(mutex_);
    events_.tool_result(agent, result.call_id, !result.is_error, agent::first_line(result.content));
}

void JsonObserver::on_agent(std::string_view name,
                            std::string_view role,
                            agent::AgentPhase state,
                            std::string_view model,
                            const std::vector<std::string>& files) {
    const std::scoped_lock lock(mutex_);
    if (state != agent::AgentPhase::start) {
        own_locked(name);
    }
    events_.agent(name, role, state != agent::AgentPhase::start, files, model);
}

void JsonObserver::on_compact(std::string_view agent, std::int64_t before, std::int64_t after) {
    const std::scoped_lock lock(mutex_);
    events_.compact(agent, before, after);
}

void JsonObserver::on_spent(const provider::UsageRecord& record) {
    const std::scoped_lock lock(mutex_);
    const auto& who = record.agent;
    if (who.empty() || who == "judge" || who == "pulse") { // no agent: nothing claims it later
        usage_locked(who.empty() ? kOwn : who, model_ref(record), record);
    } else {
        waiting_[who].push_back(record);
    }
}

// An agent makes one call at a time, so the last bill is this reply's, and the ones before it are
// of calls that gave none.
void JsonObserver::on_usage(std::string_view agent,
                            std::string_view model,
                            const provider::Usage& usage) {
    const std::scoped_lock lock(mutex_);
    provider::UsageRecord bill{.usage = usage, .cost_usd = usage.cost_usd};
    if (const auto it = waiting_.find(agent); it != waiting_.end()) {
        bill = std::move(it->second.back());
        it->second.pop_back();
        own_locked(agent);
    }
    usage_locked(agent, model, bill);
}

void JsonObserver::settle() {
    const std::scoped_lock lock(mutex_);
    while (!waiting_.empty()) {
        own_locked(std::string{waiting_.begin()->first});
    }
}

void JsonObserver::own_locked(std::string_view agent) {
    const auto it = waiting_.find(agent);
    if (it == waiting_.end()) {
        return;
    }
    for (const auto& record : it->second) {
        usage_locked(kOwn, model_ref(record), record);
    }
    waiting_.erase(it);
}

void JsonObserver::usage_locked(std::string_view agent,
                                std::string_view model,
                                const provider::UsageRecord& record) {
    const auto& u = record.usage;
    events_.usage({.agent = std::string{agent},
                   .model = std::string{model},
                   .in = u.in,
                   .out = u.out,
                   .cache_read = u.cache_read,
                   .cache_write = u.cache_write,
                   .cost_usd = record.cost_usd,
                   .cost_estimated = record.estimated});
}

void JsonObserver::on_judge(const agent::Verdict& verdict) {
    const std::scoped_lock lock(mutex_);
    events_.judge(verdict.met, verdict.gaps, verdict.wait.value_or(false));
}

void JsonObserver::on_park(const provider::Park& park) {
    const std::scoped_lock lock(mutex_);
    events_.park(park);
}

void JsonObserver::on_wait(std::string_view provider,
                           std::chrono::system_clock::time_point since,
                           std::string_view why) {
    const std::scoped_lock lock(mutex_);
    events_.wait(provider, since, why);
}

void JsonObserver::on_wait_over(std::string_view provider, bool answered) {
    const std::scoped_lock lock(mutex_);
    events_.wait_over(provider, answered);
}

void JsonObserver::on_queue(std::string_view agent,
                            std::string_view command,
                            const tools::HeavyWait& wait,
                            bool waits) {
    const std::scoped_lock lock(mutex_);
    if (waits) {
        events_.queue(agent, command, wait);
    } else {
        events_.queue_over(agent, command);
    }
}

void JsonObserver::on_restart(std::string_view agent) {
    const std::scoped_lock lock(mutex_);
    events_.restart(agent);
}

void JsonObserver::on_notice(std::string_view text) {
    const std::scoped_lock lock(mutex_);
    events_.notice(text);
}

namespace {

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the process has one stop
std::atomic<int> g_stop_fd = -1;
// A write to stdout said so: macOS tells it of a named pipe in no other way.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the process has one stdout
std::atomic<bool> g_stdout_left = false;

bool same_file(int a, int b) noexcept {
    struct stat one{};
    struct stat other{};
    return ::fstat(a, &one) == 0 && ::fstat(b, &other) == 0 && one.st_dev == other.st_dev &&
           one.st_ino == other.st_ino;
}

} // namespace

void give_up_after(int stop_fd) noexcept {
    g_stop_fd = stop_fd;
}

bool write_all(int fd, std::string_view text) noexcept {
    constexpr int kStallMs = 2000;
    // One at a time where both go to one pipe (`2>&1`): room that two threads saw one can take.
    static std::array<std::mutex, 2> mutexes;
    const bool apart = fd == STDERR_FILENO && !same_file(STDOUT_FILENO, STDERR_FILENO);
    const std::scoped_lock lock(mutexes.at(apart ? 1 : 0));
    static std::array<bool, 2> given_up{}; // stdout, stderr
    bool of_this_call = false;
    auto& gone = fd == STDOUT_FILENO   ? given_up[0]
                 : fd == STDERR_FILENO ? given_up[1]
                                       : of_this_call;
    bool stopped = false;
    while (!text.empty()) {
        if (gone) {
            return false;
        }
        std::array<pollfd, 2> on{
            {{.fd = fd, .events = POLLOUT, .revents = 0},
             {.fd = stopped ? -1 : g_stop_fd.load(), .events = POLLIN, .revents = 0}}};
        const int ready = ::poll(on.data(), on.size(), stopped ? kStallMs : -1);
        if (ready < 0 && errno != EINTR) {
            return false;
        }
        if (ready == 0) {
            gone = true;
        }
        if (ready <= 0) {
            continue;
        }
        if (on[0].revents == 0) { // the signal, and no room
            stopped = true;
            continue;
        }
        // At most what a pipe that has room takes without blocking.
        const auto n = ::write(fd, text.data(), std::min<std::size_t>(text.size(), PIPE_BUF));
        if (n < 0 && errno != EINTR && errno != EAGAIN) {
            if (errno == EPIPE && fd == STDOUT_FILENO) {
                g_stdout_left = true;
            }
            return false;
        }
        text.remove_prefix(n < 0 ? 0 : static_cast<std::size_t>(n));
    }
    return true;
}

void tell_stderr(std::string_view text) noexcept {
    static_cast<void>(write_all(STDERR_FILENO, text)); // else nobody is left to tell
}

bool stdout_widowed() noexcept {
    return g_stdout_left || os::reader_gone(STDOUT_FILENO);
}

std::string for_fd(int fd, std::string_view text) {
    return ::isatty(fd) != 0 ? ui::text::sanitize(text) : std::string{text};
}

namespace {

std::tm local_time(std::chrono::system_clock::time_point t) {
    const auto at = std::chrono::system_clock::to_time_t(t);
    std::tm local{};
    ::localtime_r(&at, &local);
    return local;
}

} // namespace

std::string until_text(std::chrono::system_clock::time_point until,
                       std::chrono::system_clock::time_point now) {
    const auto wait = std::chrono::ceil<std::chrono::seconds>(until - now);
    auto at = ui::show::clock_hm(until);
    if (wait < std::chrono::hours{1}) {
        return at;
    }
    const auto today = local_time(now);
    // Noon of the next day: 24 h later is another day's date when the clocks change.
    auto next = today;
    next.tm_mday += 1;
    next.tm_hour = 12;
    next.tm_isdst = -1;
    (void)::mktime(&next); // brings day, month and year in order
    const auto day = local_time(until);
    const auto same_day = [&day](const std::tm& other) {
        return day.tm_yday == other.tm_yday && day.tm_year == other.tm_year;
    };
    if (same_day(next)) {
        at = "tomorrow " + at;
    } else if (!same_day(today)) {
        std::array<char, 16> date{};
        const auto n = std::strftime(date.data(), date.size(), "%b %e", &day);
        at = std::format("{} {}", std::string_view{date.data(), n}, at);
    }
    return std::format("{} ({})", at, ui::show::duration(wait));
}

void StderrObserver::on_park(const provider::Park& park) {
    const auto now = std::chrono::system_clock::now();
    tell_stderr(std::format("lol: ⏸ {}; goes on by itself\n",
                            for_fd(STDERR_FILENO, out_of_fuel(park, now))));
    if (park.until - now >= std::chrono::hours{1}) { // longer than anyone waits for it unasked
        tell_stderr("lol: to go on now, stop it and run the command it prints with another model: "
                    "-m <ref> (lol models lists them)\n");
    }
}

std::string out_of_fuel(const provider::Park& park, std::chrono::system_clock::time_point now) {
    return std::format("{} is out of fuel{} until {}{}{}",
                       park.model,
                       park.stand_in.empty()
                           ? ""
                           : std::format(", and {}, which stands in for it,", park.stand_in),
                       until_text(park.until, now),
                       park.accounts.empty() ? "" : ": ",
                       park.accounts);
}

void StderrObserver::on_wait(std::string_view provider,
                             std::chrono::system_clock::time_point since,
                             std::string_view why) {
    tell_stderr(std::format("lol: ⏸ waiting for {} since {} ({}); goes on by itself\n",
                            provider,
                            ui::show::clock_hm(since),
                            for_fd(STDERR_FILENO, why)));
}

void StderrObserver::on_wait_over(std::string_view provider, bool answered) {
    if (answered) {
        tell_stderr(std::format("lol: {} answers again\n", provider));
    }
}

std::string queue_line(std::string_view command, const tools::HeavyWait& wait) {
    auto line = std::format("`{}` waits for a heavy slot", command);
    if (!wait.holder.empty()) {
        const auto where = std::filesystem::path{wait.repo}.filename().string();
        line += std::format(": `{}`{} has it", wait.holder, where.empty() ? "" : " in " + where);
    }
    if (wait.ahead > 0) {
        line += std::format(", {} more wait{} before it", wait.ahead, wait.ahead == 1 ? "s" : "");
    }
    return line;
}

// Of any agent's command: no panel shows here what the others are at.
void StderrObserver::on_queue(std::string_view agent,
                              std::string_view command,
                              const tools::HeavyWait& wait,
                              bool waits) {
    if (waits) {
        tell_stderr(std::format("lol: ⏸ {}{}\n",
                                agent == "main" ? "" : std::format("{}: ", agent),
                                for_fd(STDERR_FILENO, queue_line(command, wait))));
    }
}

void StderrObserver::on_notice(std::string_view text) {
    tell_stderr(std::format("lol: {}\n", for_fd(STDERR_FILENO, text)));
}

void JsonObserver::status(const JsonEvents::Status& status) {
    const std::scoped_lock lock(mutex_);
    events_.status(status);
}

void JsonObserver::pulse(const JsonEvents::Pulse& pulse) {
    const std::scoped_lock lock(mutex_);
    events_.pulse(pulse);
}

} // namespace lol::app
