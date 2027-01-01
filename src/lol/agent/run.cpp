#include "lol/agent/run.hpp"

#include "lol/agent/bent.hpp"
#include "lol/agent/failover.hpp"
#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <ranges>
#include <set>

namespace lol::agent {

namespace {

boost::json::object items_schema(std::string_view description) {
    return boost::json::object{
        {"type", "object"},
        {"properties",
         boost::json::object{
             {"items",
              boost::json::object{{"type", "array"},
                                  {"items", boost::json::object{{"type", "string"}}},
                                  {"description", description}}}}},
        {"required", boost::json::array{"items"}},
    };
}

} // namespace

void Goal::set_done_when(std::vector<std::string> items) {
    std::scoped_lock lock(mu_);
    pins_.done_when = std::move(items);
}

void Goal::set_gaps(std::vector<std::string> gaps) {
    std::scoped_lock lock(mu_);
    pins_.gaps = std::move(gaps);
}

Pins Goal::pins() const {
    std::scoped_lock lock(mu_);
    return pins_;
}

namespace {

CallOutcome record_done_when(Goal& goal, const provider::ToolCall& call) {
    const auto* items = call.args.if_contains("items");
    if (items == nullptr || !items->is_array() || items->get_array().empty()) {
        return CallOutcome{
            provider::ToolResult{call.id,
                                 "done_when needs {\"items\": [\"<checkable item>\", "
                                 "...]} with at least one item",
                                 true},
            true};
    }
    std::vector<std::string> list;
    for (const auto& item : items->get_array()) {
        if (!item.is_string()) {
            return CallOutcome{
                provider::ToolResult{call.id, "done_when items must be strings", true}, true};
        }
        list.emplace_back(item.get_string());
    }
    auto n = list.size();
    goal.set_done_when(std::move(list));
    return CallOutcome{provider::ToolResult{call.id, std::format("recorded {} items", n)}};
}

} // namespace

LocalTool done_when_tool(Goal& goal, bool judged) {
    LocalTool tool;
    tool.def.name = "done_when";
    tool.def.description =
        "In a run that lol's judge reads (/goal, /feature, -p), record its checkable done-when "
        "list: each item provable by a command, a test, a URL or a PR state. Call it once you have "
        "looked at the repo and before the first change; call again to refine. The judge holds you "
        "to this list after every turn.";
    tool.def.schema = items_schema("one checkable item each");
    tool.run = [&goal, judged](const provider::ToolCall& call, const CallContext& /*ctx*/) {
        return ready(judged ? record_done_when(goal, call)
                            : CallOutcome{provider::ToolResult{
                                  call.id,
                                  "not recorded: no judge reads this. Do what was asked, then end "
                                  "your turn.",
                                  true}});
    };
    return tool;
}

namespace {

// Work done on the agent's behalf (evidence, the judge), bound to its Esc. It starts on the
// agent's strand, where cancel() emits, so the check, the slot and the emit never race. An
// exception is Esc when the agent says so; otherwise a failure, returned with its message.
template <typename T>
boost::asio::awaitable<std::expected<T, std::string>>
bound_on_strand(Agent& agent, boost::asio::awaitable<T> op) {
    if (agent.cancelled()) {
        co_return std::unexpected(std::string("cancelled"));
    }
    const auto sig = agent.signal();
    try {
        co_return co_await boost::asio::co_spawn(
            agent.strand(),
            std::move(op),
            boost::asio::bind_cancellation_slot(sig->slot(), boost::asio::use_awaitable));
    } catch (const std::exception& e) {
        co_return std::unexpected(std::string(e.what()));
    }
}

template <typename T>
boost::asio::awaitable<std::expected<T, std::string>> on_behalf(Agent& agent,
                                                                boost::asio::awaitable<T> op) {
    co_return co_await boost::asio::co_spawn(
        agent.strand(), bound_on_strand(agent, std::move(op)), boost::asio::use_awaitable);
}

// Ends each gap turn. The judge does not always see what the user meant.
constexpr std::string_view kUserWins =
    "\n\nA gap that goes against the user's own words is wrong: leave it. ";
// For a gap that comes back: some have no way out but the user.
constexpr std::string_view kCannotBeMet =
    "If it cannot be met at all (two things the user wants rule each other out), show that once "
    "and "
    "put the choice to them with `ask`, with every test as it was; is it refused, decide and say "
    "so. ";
// Seen: rounds for more and more access rules, until the page answered its owner with 403.
constexpr std::string_view kMainWayIn =
    "After the fix, use the main way in again as the user would: a round that breaks it is worse "
    "than the gap. ";
// The whole report again is paid for only when the work changed. It comes with the round, not after
// the verdict: the judge reads what the user gets, and no request is spent on it alone.
constexpr std::string_view kReportKept =
    "Your last report is kept for the user, who never saw these gaps. If the work changed, end "
    "with "
    "the whole report again, as things stand now, from the first change to the last: it takes the "
    "old one's place. If not, end with what is new alone, in a line or two.";
constexpr std::string_view kWordsCame =
    "The user typed that while your report was read, and it belongs to the goal. Do it, then end "
    "with the whole report again, as things stand now, from the first change to the last: it takes "
    "the old one's place.";
constexpr std::string_view kAnswerKept = "Your answer is kept: add only what was missing.";

// A question is sent back this often: another look rarely makes a good answer better, and the
// ladder's rungs are about work.
constexpr int kAnswerRounds = 1;

// Are these the gaps of the round before? A judge words one gap anew each time.
bool alike(const std::vector<std::string>& gaps, const std::vector<std::string>& before) {
    const auto words = [](const std::vector<std::string>& from) {
        std::set<std::string> out;
        for (const auto& gap : from) {
            out.merge(words_of(gap));
        }
        return out;
    };
    const auto now = words(gaps);
    const auto then = words(before);
    return gaps == before || std::min(said_in(now, then), said_in(then, now)) >= 60;
}

// Does the gap open with what owes it (prompts/judge.md): `item 2: …`, or words of the goal in
// quotes?
bool is_owed(std::string_view gap, std::size_t items, std::string_view goal) {
    constexpr std::string_view kItem = "item ";
    if (gap.starts_with(kItem)) {
        std::size_t n = 0;
        const auto rest = gap.substr(kItem.size());
        const auto [end, ec] = std::from_chars(rest.data(), rest.data() + rest.size(), n);
        return ec == std::errc{} && n > 0 && n <= items &&
               rest.substr(static_cast<std::size_t>(end - rest.data())).starts_with(':');
    }
    const auto close = gap.find("\":", 1);
    return gap.starts_with('"') && close != gap.npos && close > 1 &&
           goal.contains(folded(gap.substr(1, close - 1)));
}

// What the judge is asked about, as it reads it: the goal, each line the user added and each item
// without keys by itself, since one that names a key's header reaches into the next otherwise. What
// the judge quotes is looked up in these, too.
Pins as_shown(const Agent& agent, const Pins& pins) {
    const auto each = [&agent](std::vector<std::string> texts) {
        for (auto& text : texts) {
            text = agent.scrubbed(text);
        }
        return texts;
    };
    return {.goal = agent.scrubbed(pins.goal),
            .done_when = each(pins.done_when),
            .user_lines = each(pins.user_lines)};
}

// A judge that finds one more thing each round buries a finished run: beside gaps that say what
// owes them, those that do not go. Alone they stay, since the judge may be right and only miss the
// form.
void keep_owed(std::vector<std::string>& gaps, const Pins& pins) {
    const auto goal = folded(pins.goal_with_user_lines());
    const auto owed = [&](const std::string& gap) {
        return is_owed(gap, pins.done_when.size(), goal);
    };
    if (std::ranges::any_of(gaps, owed)) {
        std::erase_if(gaps, std::not_fn(owed));
    }
}

// What the goal needs did not end in time, and still runs: one look, then a longer wait.
constexpr std::string_view kStillAtWork =
    "What you wait for is still at work. Look at its output once: if it hangs or goes round, stop "
    "it and fix the cause; if it gets on, end your turn again and lol waits longer.";

constexpr int kIdleWaits = 3;
// In all, whatever progress the judge sees: a server restarted again and again, each time called
// progress, is no endless run either. Progress in the evidence itself starts the count again.
constexpr int kMostWaits = 2 * kIdleWaits;
// However often the work moved between them: a run is never held by waits for ever.
constexpr int kWaitsInAll = 4 * kMostWaits;

boost::asio::awaitable<bool> sleep_for(std::chrono::milliseconds how_long) {
    boost::asio::steady_timer timer(co_await boost::asio::this_coro::executor, how_long);
    co_await timer.async_wait(boost::asio::use_awaitable);
    co_return true;
}

double median(std::vector<double> values) {
    std::ranges::sort(values);
    const auto mid = values.size() / 2;
    return values.size() % 2 == 1 ? values[mid] : (values[mid - 1] + values[mid]) / 2;
}

// Keeps the agent's own models once the piece went to the strongest one: the next request of the
// session is the user's again.
class ModelsBack {
public:
    explicit ModelsBack(Agent& agent) : agent_(agent), models_(agent.spec().models) {}

    ModelsBack(const ModelsBack&) = delete;
    ModelsBack& operator=(const ModelsBack&) = delete;
    ModelsBack(ModelsBack&&) = delete;
    ModelsBack& operator=(ModelsBack&&) = delete;

    ~ModelsBack() {
        if (moved_) {
            agent_.use_models(models_);
        }
    }

    void move_to(std::string model) {
        moved_ = true;
        agent_.use_models({std::move(model)});
    }

    [[nodiscard]] bool moved() const { return moved_; }

private:
    Agent& agent_;
    std::vector<std::string> models_;
    bool moved_ = false;
};

// The judge's verdict, asked again after a reply that is none, with a growing pause where the
// provider failed: never a failed run. Unset: Esc. An error: it never answered.
boost::asio::awaitable<std::optional<std::expected<Verdict, Failure>>>
verdict_of(Agent& agent,
           Judging& judging,
           const Pins& pins,
           const Evidence& evidence,
           Observer& observer) {
    std::expected<Verdict, Failure> verdict = std::unexpected(Failure{});
    auto pause = judging.judge_backoff;
    for (int attempt = 0; attempt < kJudgeTries && !agent.cancelled(); ++attempt) {
        // A reply that was cut, or held no verdict, is no outage: no pause makes the next better.
        if (attempt > 0 && verdict.error().cause == Failure::Cause::provider) {
            (void)co_await on_behalf(agent, sleep_for(pause));
            pause *= 2;
            if (agent.cancelled()) {
                break;
            }
        }
        auto judged = co_await on_behalf(
            agent,
            judging.judge.judge(
                pins.goal_with_user_lines(), pins.done_when, evidence, failover_notice(observer)));
        if (judged && *judged) {
            co_return std::move(*judged);
        }
        verdict = std::unexpected(
            judged ? judged->error()
                   : Failure{.message = judged.error(), .cause = Failure::Cause::provider});
        const auto cause = verdict.error().cause;
        if (needs_person(cause) || cause == Failure::Cause::content ||
            judging.judge.cuts() >= kJudgeCuts) {
            // A key, a payment, a certificate, a filter, or no room: asking again changes nothing.
            break;
        }
    }
    if (agent.cancelled()) {
        co_return std::nullopt;
    }
    co_return verdict;
}

// What `diff` shows of `file`, from git's own header on; empty when it names no such file.
std::string_view part_about(std::string_view diff, std::string_view file) {
    const auto header = std::format(" b/{}", file);
    while (!diff.empty()) {
        const auto next = diff.find("\ndiff --git ");
        const auto part = diff.substr(0, next == diff.npos ? diff.size() : next + 1);
        if (part.substr(0, part.find('\n')).ends_with(header)) {
            return part;
        }
        diff.remove_prefix(part.size());
    }
    return {};
}

// The change a yes is given for: the diff without the lines that say where it stands and what the
// file hashes to, or, where git shows none, what the scan says (`rows`).
std::uint64_t change_key(std::string_view file, std::string_view diff, std::string_view rows) {
    auto key = fnv1a(file);
    if (diff.empty()) {
        return fnv1a(rows, key);
    }
    while (!diff.empty()) {
        const auto line = diff.substr(0, std::min(diff.find('\n'), diff.size() - 1) + 1);
        if (!line.starts_with("@@ ") && !line.starts_with("index ")) {
            key = fnv1a(line, key);
        }
        diff.remove_prefix(line.size());
    }
    return key;
}

// Beside a `met`: the gaps for tests the run bent to get there. Each file is asked about once while
// its change_key() stays the same, so a judge or an agent that insists costs one round.
boost::asio::awaitable<std::vector<std::string>> bent_gaps(Agent& agent,
                                                           Judging& judging,
                                                           const Pins& pins,
                                                           const Evidence& evidence,
                                                           std::set<std::uint64_t>& asked_about,
                                                           Observer& observer) {
    auto files = bent_tests(evidence.loosened);
    if (!files.empty()) {
        files = (co_await on_behalf(agent, judging.evidence.there_before(files)))
                    .value_or(std::vector<std::string>{});
    }
    if (files.empty()) {
        co_return std::vector<std::string>{};
    }
    const auto diff = (co_await on_behalf(agent, judging.evidence.diff_of(files, agent.known())))
                          .value_or("(git does not show it)"); // empty for one git has never had
    std::erase_if(files, [&](const std::string& f) {
        const auto rows = rows_of(evidence.loosened, {f});
        return !asked_about.insert(change_key(f, part_about(diff, f), rows)).second;
    });
    if (files.empty()) {
        co_return std::vector<std::string>{};
    }
    std::string shown;
    for (const auto& file : files) {
        shown += part_about(diff, file);
    }
    // Without keys, each by itself, before they are one question.
    const auto change =
        agent.scrubbed(rows_of(evidence.loosened, files)) + (shown.empty() ? diff : shown);
    const auto goal = pins.goal_with_user_lines();
    const auto sources = read_before(evidence, files);
    const auto answer = co_await on_behalf(
        agent, judging.judge.ask(bent_question(goal, sources, change), failover_notice(observer)));
    if (!answer || !*answer) {
        // The judge that said `met` a moment ago is gone: its verdict stands, and the report says
        // which checks the run loosened.
        co_return std::vector<std::string>{};
    }
    std::vector<std::string> gaps;
    for (const auto& file : unasked(**answer, files, goal, sources)) {
        gaps.push_back(name_change(file,
                                   rows_of(evidence.loosened, {file}),
                                   !part_about(diff, file).empty(),
                                   gaps.empty()));
    }
    co_return gaps;
}

// The proofs the judge named, kept beyond the evidence window. Returns how many items are newly
// proved.
std::size_t keep_proofs(CommandLog& log, const Pins& pins, const Verdict& verdict) {
    if (!pins.done_when.empty()) {
        log.keep_proofs_of(pins.done_when);
    }
    std::size_t fresh = 0;
    for (const auto& p : verdict.proved) {
        const auto item =
            p.item > 0 && p.item <= pins.done_when.size() ? pins.done_when[p.item - 1] : p.text;
        if (item.empty()) {
            continue;
        }
        fresh += log.prove(item, p.call) == CommandLog::Proved::first ? 1U : 0U;
    }
    return fresh;
}

// Does `line` run the whole of `gate`, and not a part of it (`bin/check src/a.cpp`)? One it does
// not know (`timeout 9m bin/check`) costs a round; one wrongly taken for it would hide old proofs.
bool runs_whole(std::string_view line, std::string_view gate) {
    for (auto at = line.find(gate); at != line.npos; at = line.find(gate, at + 1)) {
        const auto head = line.substr(0, at);
        const auto before = head.substr(0, head.find_last_not_of(' ') + 1);
        const auto after = line.substr(at + gate.size());
        const auto next = after.substr(std::min(after.find_first_not_of(' '), after.size()));
        const bool starts = before.empty() || before.ends_with("&&") || before.ends_with(';') ||
                            before.ends_with('(') || before == "heavy" ||
                            before.ends_with(" heavy");
        const bool ends = next.empty() || (next != after && next.starts_with("2>")) ||
                          std::string_view("|&;>)").contains(next.front());
        if (starts && ends) {
            return true;
        }
    }
    return false;
}

// Did the command pass, and all that its exit code hides? `bin/check | tail` ends with 0 however
// the gate went; the bash tool then says how each part ended (15 § 3), as `[exit codes of the pipe:
// 2 0]` or `[exit codes: npm 1 | tail 0; git -]`. Which part is the check is app's to read; here
// any that is red will do, as one too many (a `grep` without a match) costs a round at most.
bool passed(const CommandRecord& call) {
    if (call.tool != "bash" || call.exit_code != 0) {
        return false;
    }
    const std::string_view output = call.output;
    const auto row = output.substr(std::min(output.rfind("[exit codes"), output.size()));
    return std::ranges::none_of(
        row.substr(0, row.find(']')) | std::views::split(' '), [](auto part) {
            const std::string_view word(part);
            int code = 0;
            const auto [end, ec] = std::from_chars(word.data(), word.data() + word.size(), code);
            const auto behind = word.substr(static_cast<std::size_t>(end - word.data()));
            return ec == std::errc{} && code != 0 && (behind.empty() || behind == ";");
        });
}

constexpr std::string_view kOldProofs = "These proofs are older than the last merge (#";

// Beside a `met`: a PR can break what one before it proved, and a proof counts for the whole run.
// The first merge after a proof is as a rule that of the PR it was made on, whose head held its
// base's tip: it brings nothing the proof had not seen. So the items whose command last passed
// before two or more of the run's merges, as one gap; none when the gate of one of these PRs passed
// after them all. A later pass counts when it is one of `saw` (saw_merges()). Only commands: what a
// page, a file or GitHub (`gh`) showed is no check that a merge turns red. And only this run's: the
// log keeps those of the session's goals before it.
std::optional<std::string> old_proofs(const Agent& agent,
                                      const CommandLog& log,
                                      std::vector<PrEntry> prs,
                                      const std::set<std::uint64_t>& saw) {
    std::erase_if(prs, [](const PrEntry& pr) { return pr.state != "merged"; });
    const auto merges_since = [&prs](std::chrono::steady_clock::time_point at) {
        return std::ranges::count_if(prs, [at](const PrEntry& pr) { return pr.merged_here >= at; });
    };
    auto old = log.proofs();
    std::erase_if(old, [&](const ProofRecord& p) {
        return p.call.seq <= log.earlier() || p.call.tool != "bash" ||
               p.call.command.starts_with("gh ") || merges_since(p.call.at) < 2;
    });
    if (old.empty()) {
        return std::nullopt;
    }
    for (const auto& call : log.last(CommandLog::kRecordsKept)) {
        const auto merges = merges_since(call.at);
        if (merges >= 2 || !passed(call) || !saw.contains(call.seq)) {
            continue;
        }
        if (merges == 0 && std::ranges::any_of(prs, [&](const PrEntry& pr) {
                return !pr.gate_cmd.empty() &&
                       runs_whole(call.command, agent.scrubbed(pr.gate_cmd));
            })) {
            return std::nullopt;
        }
        std::erase_if(old, [&](const ProofRecord& p) { return p.call.command == call.command; });
    }
    if (old.empty()) {
        return std::nullopt;
    }
    const auto& last = *std::ranges::max_element(prs, {}, &PrEntry::merged_here);
    std::string items;
    for (const auto& p : old) {
        items += std::format("{}{}: `{}`",
                             items.empty() ? "" : "; ",
                             opening(agent.scrubbed(p.item), 120),
                             opening(p.call.command, 200));
    }
    // The first one's base: a stacked PR names the branch below it, which is gone by now.
    const auto& base = prs.front().base;
    return std::format("{}{}): {}. Run them again on {}, up to date, and report; one that cannot "
                       "run any more you name in the report.",
                       kOldProofs,
                       last.number,
                       items,
                       base.empty() ? "the default branch" : base);
}

// The commit that merging `pr` made, as the call that merged it was told; empty: not known.
std::string merge_commit(const std::vector<CommandRecord>& calls, int pr) {
    const auto merged = std::format("PR #{} merged", pr);
    constexpr std::string_view kSha = ": merge sha ";
    constexpr std::string_view kElsewhere =
        "\nThis is about a PR of another repository"; // pr_write
    std::string sha;
    for (const auto& call : calls) {
        const auto at = call.output.find(kSha);
        // It can be that number of another repository, as the answer then says.
        if (call.tool == "pr_write" && !call.output.contains(kElsewhere) &&
            call.output.starts_with(merged) && at != call.output.npos) {
            const auto from = at + kSha.size();
            sha = call.output.substr(from, call.output.find(' ', from) - from);
        }
    }
    return sha.find_first_not_of("0123456789abcdef") == sha.npos ? sha : std::string();
}

// The commits a checkout has to have for what ran in it at `at` to have seen the merges before
// that: the last one into each branch, which holds those before it there. One of them empty: not
// known.
std::vector<std::string> merged_before(std::chrono::steady_clock::time_point at,
                                       const std::vector<PrEntry>& prs,
                                       const std::vector<CommandRecord>& calls) {
    std::map<std::string, PrEntry> last; // by branch
    for (const auto& pr : prs) {
        // One from before this lol began came before all it ran.
        if (pr.state == "merged" && pr.merged_here < at &&
            pr.merged_here > last[pr.base].merged_here) {
            last[pr.base] = pr;
        }
    }
    std::vector<std::string> out;
    for (const auto& [base, pr] : last) {
        if (pr.number != 0) {
            out.push_back(merge_commit(calls, pr.number)); // empty: merged elsewhere, or not said
        }
    }
    return out;
}

// GitHub merges, and not this checkout, so a check that ran later need not have seen it. These
// calls (CommandRecord::seq) did: the files each ran on are what its checkout holds now, and that
// has what was merged before it. One of which that is not known costs a round, and never hides an
// old proof.
boost::asio::awaitable<std::set<std::uint64_t>> saw_merges(EvidenceCollector& git,
                                                           const CommandLog& log,
                                                           const std::vector<PrEntry>& prs,
                                                           const std::vector<CheckFact>& checks) {
    const auto calls = log.last(CommandLog::kRecordsKept);
    std::set<std::uint64_t> out;
    std::map<std::pair<std::filesystem::path, std::vector<std::string>>, bool> has;
    for (const auto& check : checks) {
        const auto call =
            std::ranges::find_if(calls.rbegin(), calls.rend(), [&check](const CommandRecord& c) {
                return CallRef{.agent = c.agent, .id = c.id} == check.call;
            });
        if (check.tree != CheckFact::Tree::same || check.top.empty() || call == calls.rend() ||
            call->command != check.command) {
            continue;
        }
        auto commits = merged_before(call->at, prs, calls);
        if (commits.empty() || std::ranges::contains(commits, std::string())) {
            continue;
        }
        const auto [it, first] = has.try_emplace({check.top, std::move(commits)}, false);
        if (first) {
            it->second = co_await git.has_commits(check.top, it->first.second);
        }
        if (it->second) {
            out.insert(call->seq);
        }
    }
    co_return out;
}

} // namespace

void Watchdog::close(Sample now, std::size_t items) {
    const auto n = static_cast<double>(std::max<std::size_t>(items, 1));
    const auto wall = std::chrono::duration<double>(now.at - open_since_.at).count() / n;
    const auto spend = (now.spent - open_since_.spent) / n;
    for (std::size_t i = 0; i < std::max<std::size_t>(items, 1); ++i) {
        walls_.push_back(wall);
        spends_.push_back(spend);
    }
    open_since_ = now;
    scale_ = 1;
}

std::optional<std::string> Watchdog::overdue(Sample now) {
    if (walls_.size() < kMinClosed) {
        return std::nullopt;
    }
    const auto wall = std::chrono::duration<double>(now.at - open_since_.at).count();
    const auto spend = now.spent - open_since_.spent;
    const auto wall_median = median(walls_);
    const auto spend_median = median(spends_);
    const auto walls = wall_median > 0 ? wall / wall_median : 0;
    const auto spends = spend_median > 0 ? spend / spend_median : 0;
    const bool by_wall = walls > kFactor * scale_;
    const auto times = by_wall ? walls : spends;
    if (times <= kFactor * scale_) {
        return std::nullopt;
    }
    while (kFactor * scale_ < times) { // however far it is by now: one rung, till it doubles
        scale_ *= 2;
    }
    return std::format(
        "What is open has taken {:.0f}x the median {} of the {} items closed so far. "
        "Find what holds it up, and take a shorter way to the same result.",
        times,
        by_wall ? "wall time" : "spend",
        walls_.size());
}

boost::asio::awaitable<RunResult>
drive(Agent& agent, Goal& goal, std::string prompt, Judging* judging, Observer& observer) {
    RunResult result;
    Ladder ladder;
    ModelsBack models(agent);
    std::optional<std::uint64_t> last_fingerprint;
    std::optional<std::uint64_t> wait_work; // Evidence::work() at the last wait
    int idle_waits = 0;                     // in a row, with no progress between them
    int waits = 0;          // since the work last moved, where the judge asked for one
    int all_waits = 0;      // in all, where the judge asked for one
    int last_waits = 0;     // in all, where the run would have ended
    std::string strong_try; // set while the strongest model has its one try: what came before
    std::string last_text;
    std::vector<std::string> last_gaps;
    int same_gaps = 0; // rounds in a row whose gaps were those of the round before
    bool talked = false;
    int answer_rounds = 0; // a question sent back
    int round = 0;         // of gaps sent back
    std::vector<std::string> sent_back;
    std::vector<LeftOpen> open;          // what without_wishes() took out, over all rounds
    std::set<std::uint64_t> asked_about; // change_key() of each test the run bent
    // Once a run, whatever comes of it. After a resume the gaps it goes on from say so, unless
    // another round came between.
    bool old_proofs_asked = std::ranges::any_of(
        goal.pins().gaps, [](const std::string& gap) { return gap.starts_with(kOldProofs); });
    int still = 0; // rounds in a row in which nothing landed: no change, proof, PR or plan step
    std::optional<std::uint64_t> last_landed;
    const auto sample = [judging, &agent] {
        // What it waited (CI, a review, a heavy slot) is no work on the item.
        return Watchdog::Sample{.at = judging->now() - agent.held(),
                                .spent = judging->spent ? judging->spent() : 0.0};
    };
    std::optional<Watchdog> watchdog;
    if (judging != nullptr) {
        watchdog.emplace(sample());
    }

    const auto conversation =
        judging == nullptr ? std::string{} : said_before(agent.history(), agent.known());
    // What the run delivers, and, without lol's own word in it, what the judge reads.
    Report own;
    auto& report = judging != nullptr && judging->report != nullptr ? *judging->report : own;
    if (judging != nullptr) {
        if (!report.kept()) { // none stored: an older lol's, or killed before it was
            report = report_before_stop(agent.history(), goal.pins().goal);
        }
        // Told in `prompt`. Whether it still holds is for what comes of this turn to say.
        auto gaps = goal.pins().gaps;
        std::erase(gaps, kNoJudge);
        goal.set_gaps(std::move(gaps));
    }
    // Esc, or a signal that ends lol like one: a report that was written is still delivered.
    const auto cancelled = [&] {
        result.status = RunResult::Status::cancelled;
        result.report = report.kept() ? report.text() : std::string{};
        return std::move(result);
    };
    const auto reported = [&report](std::string_view why) {
        return std::format("{}\n\n{}", report.text(), why);
    };
    // The work stands. Whether the run is over, or a person has to bring back who would prove it.
    const auto deferred = [&](std::string_view why,
                              Failure::Cause cause = Failure::Cause::other,
                              std::string failure = {}) {
        result.status = RunResult::Status::deferred;
        result.report = reported(why);
        if (needs_person(cause)) {
            result.cause = cause;
            result.why = std::move(failure);
        }
        return std::move(result);
    };
    for (;;) {
        auto end = co_await agent.run(std::move(prompt));
        if (end.status == TurnEnd::Status::cancelled) {
            report.add(std::move(end.text));
            co_return cancelled();
        }
        if (end.status == TurnEnd::Status::asked) {
            result.status = RunResult::Status::asked; // never judged: the answers come first
            co_return result;
        }
        if (!end.reported.empty()) {
            report.add(std::move(end.reported));
        }
        // What lol had to stop is the ladder's in a judged run; in any other nobody takes over.
        if (end.stopped ? judging == nullptr : end.status == TurnEnd::Status::failed) {
            if (!strong_try.empty() && end.cause != Failure::Cause::other) {
                // The one more try did not come about: what was done and tried before it stands.
                // Every rung was climbed, so the run is over, whoever could bring that model back.
                const auto why =
                    std::format("{}\n- once more on {}: {}", strong_try, agent.model(), end.text);
                co_return deferred(why);
            }
            result.status = RunResult::Status::failed;
            result.why = end.text;
            result.report = std::move(end.text);
            if (report.kept()) {
                result.report += "\n\nReported before that:\n" + report.text();
            }
            result.cause = end.cause;
            co_return result;
        }
        if (!end.stopped || !report.kept()) {
            report.add(end.text);
        }
        result.report = report.text();
        if (judging == nullptr) {
            result.status = RunResult::Status::done;
            co_return result;
        }

        auto pins = goal.pins();
        pins.user_lines = agent.user_lines();
        observer.on_judging(judging->judge.model());
        // Esc during evidence or judging aborts them and ends the drive; a late verdict is dropped.
        auto collected = co_await on_behalf(
            agent, judging->evidence.collect(report.said(), judging->commands, pins.goal));
        if (agent.cancelled()) {
            co_return cancelled();
        }
        if (!collected) {
            result.status = RunResult::Status::failed;
            result.report = reported("lol: collecting evidence failed: " + collected.error());
            co_return result;
        }
        if (judging->running) {
            collected->running = judging->running();
        }
        collected->conversation = conversation;
        collected->sent_back = sent_back;
        if (judging->loosened && collected->changed()) {
            auto rows = co_await on_behalf(agent, judging->loosened());
            if (agent.cancelled()) {
                co_return cancelled();
            }
            collected->loosened = rows ? std::move(*rows) : "unknown: " + rows.error();
        }
        if (judging->hosts && collected->changed()) {
            auto line = co_await on_behalf(agent, judging->hosts());
            if (agent.cancelled()) {
                co_return cancelled();
            }
            collected->hosts = std::move(line).value_or(""); // the callback logs why
        }
        if (judging->data) {
            auto rows = co_await on_behalf(agent, judging->data());
            if (agent.cancelled()) {
                co_return cancelled();
            }
            collected->data = std::move(rows).value_or(""); // the same
        }
        if (judging->unpushed) {
            auto line = co_await on_behalf(agent, judging->unpushed());
            if (agent.cancelled()) {
                co_return cancelled();
            }
            collected->unpushed = std::move(line).value_or(""); // the same
        }
        if (judging->checks) {
            auto checks = co_await on_behalf(agent, judging->checks());
            if (agent.cancelled()) {
                co_return cancelled();
            }
            // Without them the change epoch says what is current, as far as it knows.
            collected->checks = std::move(checks).value_or(std::vector<CheckFact>{});
            for (auto& check : collected->checks) { // as the log has the call it is about
                check.command = shown_call("bash", check.command, agent.known());
            }
        }
        const auto& evidence = *collected;
        const auto asked = as_shown(agent, pins);
        auto judged = co_await verdict_of(agent, *judging, asked, evidence, observer);
        if (!judged) {
            co_return cancelled();
        }
        if (!*judged) {
            // The work stands; only its proof is missing. A failed run would throw it away.
            auto& failure = judged->error();
            if (needs_person(failure.cause)) {
                auto gaps = goal.pins().gaps;
                gaps.emplace_back(kNoJudge);
                goal.set_gaps(std::move(gaps));
                report.stands(); // delivered, whatever its form
            }
            const auto why = std::format(
                "Deferred: the judge gave no verdict ({}); the work above stands, but is not "
                "proven. {}",
                failure.message,
                needs_person(failure.cause)
                    ? "Once that is put right, the run goes on from here, for its proof."
                    : "Ask for the proof in this session, and nothing is done again.");
            co_return deferred(why, failure.cause, std::move(failure.message));
        }
        auto verdict = std::move(**judged);
        keep_open(open, verdict, pins.done_when);
        if (verdict.gaps.empty() && !agent.awaits(Agent::Since::session)) {
            verdict.met = true; // it would wait, and nothing runs that could still bring anything
        }
        if (verdict.met) {
            auto gaps = co_await bent_gaps(agent, *judging, asked, evidence, asked_about, observer);
            if (agent.cancelled()) {
                co_return cancelled();
            }
            if (!gaps.empty()) {
                verdict.met = false;
                verdict.gaps = std::move(gaps);
                verdict.progress = verdict.progress_said = true;
            }
        }
        if (verdict.met && end.stopped && !report.kept()) {
            // Met or not, the user is owed a report, and all there is is why lol ended the turn.
            verdict = Verdict{.met = false, .gaps = {"there is no final report: " + end.text}};
        }
        if (const auto fresh = keep_proofs(judging->commands, pins, verdict); fresh > 0) {
            watchdog->close(sample(), fresh);
        }
        if (verdict.met && judging->user_waits && judging->user_waits()) {
            // This verdict is not of what they typed: main does that first, and is judged anew.
            if (co_await agent.news(Agent::Since::session, std::chrono::milliseconds{0})) {
                if (!end.stopped) {
                    report.stands();
                }
                prompt = kWordsCame;
                continue;
            }
        }
        std::optional<std::string> old;
        if (verdict.met && !old_proofs_asked) {
            const auto prs = judging->evidence.own_prs();
            old = old_proofs(agent, judging->commands, prs, {});
            if (old) { // git is asked only then
                const auto saw = co_await on_behalf(
                    agent, saw_merges(judging->evidence, judging->commands, prs, evidence.checks));
                if (agent.cancelled()) {
                    co_return cancelled();
                }
                old = old_proofs(
                    agent, judging->commands, prs, saw.value_or(std::set<std::uint64_t>{}));
            }
        }
        if (verdict.met && !old) {
            // Before anybody hears that the run is done: what it merged may turn its base red.
            if (co_await agent.landed([&observer] {
                    observer.on_judge(Verdict{.met = false, .gaps = {}, .wait = true});
                })) {
                if (!end.stopped) {
                    report.stands();
                }
                prompt.clear();
                continue;
            }
            if (agent.cancelled()) {
                co_return cancelled();
            }
        }
        if (old) {
            verdict = Verdict{.met = false,
                              .gaps = {*old},
                              .progress = true,
                              .progress_said = true,
                              .wait = false};
        }
        observer.on_judge(verdict);
        result.verdicts.push_back(verdict);
        if (old) {
            // The judge was content: this round is none of the ladder's, and the judge is not told
            // of it as a gap of its own, or it would hold the run to a command that is gone.
            old_proofs_asked = true;
            goal.set_gaps(verdict.gaps);
            if (!end.stopped) {
                report.stands();
            }
            prompt = std::format("{}{}{}", gaps_turn(verdict.gaps), kUserWins, kReportKept);
            continue;
        }
        if (verdict.met) {
            result.report = with_all_sections(report.said()) + report.owed() + left_open(open);
            result.status = RunResult::Status::met;
            co_return result;
        }
        const auto fp = evidence.fingerprint();
        // Only the work counts the waits again: a server's new output, or a check run once more,
        // is no step towards the goal.
        if (const auto work = evidence.work(); wait_work != work) {
            waits = 0;
            wait_work = work;
        }
        // Waiting costs nothing, and what comes is the next turn. A server that is started again
        // and again brings news for ever, though: then the ladder takes over.
        idle_waits = !verdict.wait.value_or(false) || verdict.progress ? 0 : idle_waits + 1;
        if (verdict.wait.value_or(false) && idle_waits <= kIdleWaits && waits < kMostWaits &&
            all_waits < kWaitsInAll) {
            ++waits;
            ++all_waits;
            // For a while, longer each time it is still at work: a judge that took a server for a
            // suite would wait for ever.
            const auto longest = judging->end_wait * (1 << std::clamp(idle_waits - 1, 0, 3));
            if (co_await agent.news(Agent::Since::session, longest)) {
                prompt.clear();
                continue;
            }
            if (agent.cancelled()) {
                co_return cancelled();
            }
            if (agent.awaits(Agent::Since::session)) {
                // No reason to change approach, which is what a gap turn would ask for.
                prompt = kStillAtWork;
                continue;
            }
        }
        if (!end.stopped) {
            report.stands(); // the judge sends it back for more: what comes now adds to it
        }
        if (verdict.gaps.empty()) {
            verdict.gaps.emplace_back(kStillAtWork);
        }
        keep_owed(verdict.gaps, asked);
        ++round;
        for (const auto& gap : verdict.gaps) {
            sent_back.push_back(std::format("round {}: {}", round, gap));
        }
        goal.set_gaps(verdict.gaps);
        if (verdict.answer && !evidence.changed()) {
            if (++answer_rounds > kAnswerRounds) {
                result.report = report.text();
                result.status = RunResult::Status::done;
                co_return result;
            }
            prompt = std::format("{}{}{}", gaps_turn(verdict.gaps), kUserWins, kAnswerKept);
            continue;
        }
        // No new fact, and the same words or the same gaps again: another round would bring the
        // same.
        const bool same = alike(verdict.gaps, last_gaps);
        same_gaps = same ? same_gaps + 1 : 0;
        const bool repeats = end.text == last_text || same;
        const bool stuck = last_fingerprint == fp && (repeats || talked);
        talked = last_fingerprint == fp; // one round of mere rewording may fix an answer
        last_text = end.text;
        last_gaps = verdict.gaps;
        last_fingerprint = fp;
        const auto landed =
            fnv1a(evidence.pr_states + evidence.ledger + evidence.status_yml, evidence.work());
        still = last_landed == landed ? still + 1 : 0;
        last_landed = landed;
        const auto strongest = judging->strongest ? judging->strongest() : std::string{};
        const bool one_more = !models.moved() && !strongest.empty() && strongest != agent.model();
        // Rung 3's promise: one strong try before a human hears of it. What runs beside this piece
        // goes on. `tried`: what came before, for the model and for the report if it fails too.
        // Returns the turn it starts with.
        const auto hand_over = [&](std::string tried) {
            models.move_to(strongest);
            ladder = Ladder{};
            strong_try = std::move(tried);
            observer.on_notice(std::format("lol: no progress; one more try on {}", strongest));
            return std::format("{}\n\nThe run got no further, so this piece now runs once more on "
                               "{}, the strongest model of the staff. What came before:\n{}\n\n{}",
                               gaps_turn(verdict.gaps),
                               strongest,
                               strong_try,
                               kReportKept);
        };
        std::string why; // the run ends here
        const auto overdue = stuck ? std::optional<std::string>{} : watchdog->overdue(sample());
        // Progress is what changed, not what the judge says: a verdict without the field counts
        // only when its gaps moved, and the third round on the same gaps, or the third in which
        // nothing landed (a judge may word one gap anew each time), climbs whatever it says.
        const bool moved = (verdict.progress_said ? verdict.progress : !same) &&
                           same_gaps < kSameGapsClimb && still < kSameGapsClimb &&
                           !(same && still > 0);
        if (stuck && strong_try.empty()) {
            if (one_more) { // it only says that it is done: another model may do it
                prompt = hand_over(not_proven(verdict.gaps));
                continue;
            }
            why = not_proven(verdict.gaps);
        } else if (!strong_try.empty() && (stuck || !moved)) {
            // The strongest model had its one try (rung 3) and got no further either.
            why = std::format("{}\n- once more on {}: still open: {}",
                              strong_try,
                              agent.model(),
                              verdict.gaps.empty() ? std::string("(none named)")
                                                   : verdict.gaps.front());
        } else {
            strong_try.clear(); // it got somewhere: the ladder goes on as usual
            auto climb = ladder.next(verdict, moved, agent.scrubbed(end.text));
            if (overdue && !climb.turn.empty()) { // slow is not stuck: the ladder says that alone
                climb.turn += "\n\n" + *overdue;
            }
            if (climb.exhausted && one_more) {
                prompt = hand_over(std::move(climb.deferred));
                continue;
            }
            if (!climb.exhausted || climb.deferred.empty()) {
                prompt = std::move(climb.turn);
                prompt += kUserWins;
                prompt += same ? kCannotBeMet : std::string_view{};
                prompt += kMainWayIn;
                prompt += kReportKept;
                continue;
            }
            why = std::move(climb.deferred);
        }
        if (verdict.wait.value_or(true) && ++last_waits <= kIdleWaits) {
            // The judge did not say that nothing is needed from a command that still runs. Ending
            // would stop it in `lol -p`, so what it brings comes first; for a while, as a server
            // that keeps printing never reports.
            if (co_await agent.news(Agent::Since::run, judging->end_wait)) {
                prompt.clear();
                continue;
            }
            if (agent.cancelled()) {
                co_return cancelled();
            }
        }
        if (end.stopped && !report.kept() && !evidence.changed()) {
            // Not one whole answer came and nothing was done. The ladder made the second
            // try: the same model on the same history would only cost the same once more.
            result.status = RunResult::Status::failed;
            result.cause = Failure::Cause::provider;
            result.why = end.text;
            result.report =
                end.text + "\nIt was asked again and got no further; another model may.";
            co_return result;
        }
        co_return deferred(why);
    }
}

} // namespace lol::agent
