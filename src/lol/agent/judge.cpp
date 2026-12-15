#include "lol/agent/judge.hpp"

#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"
#include "lol/prompt/render.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <format>
#include <set>

namespace lol::agent {

namespace fs = std::filesystem;

namespace {

// A recorded command on one ledger line: line breaks and tabs shown escaped.
std::string one_line(std::string_view command) {
    std::string out;
    out.reserve(command.size());
    for (const char c : command) {
        if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else {
            out += c;
        }
    }
    return out;
}

// A plan's status.yml is a few hundred bytes; more is shown cut, never loaded whole.
constexpr std::size_t kStatusYmlMax = std::size_t{64} * 1024;

std::string_view trim(std::string_view s) {
    auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string_view::npos) {
        return {};
    }
    return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

// docs/idea/03 § The escalation ladder, one instruction per rung.
constexpr std::array<std::string_view, Ladder::kRungs> kRungText = {
    "Escalation rung 1 of 4: the last round made no progress. Change approach: restate the "
    "problem, list your assumptions, test the weakest one first, then take a new route.",
    "Escalation rung 2 of 4: still no progress. Go deeper: build a minimal repro, bisect, read the "
    "dependency's source and issue tracker, web search the exact error, add instrumentation.",
    "Escalation rung 3 of 4: still no progress. Widen: run parallel explorers (task, role "
    "explore) on competing hypotheses, and give the stuck piece to the strongest model in the "
    "profile (task with model).",
    "Escalation rung 4 of 4: still no progress. Route around: pick another library or design that "
    "meets the same done-when, and build that instead.",
};

} // namespace

// ---- verdict ---------------------------------------------------------------------------------

namespace {

bool is_verdict_object(const boost::json::value& v) {
    if (!v.is_object()) {
        return false;
    }
    const auto* verdict = v.get_object().if_contains("verdict");
    return verdict != nullptr && verdict->is_string() &&
           (verdict->get_string() == "met" || verdict->get_string() == "not_met");
}

} // namespace

std::expected<Verdict, std::string> parse_verdict(std::string_view text) {
    // Prose around the JSON may hold braces of its own. A `{` or `[` that starts one complete JSON
    // value is consumed as a unit (an object nested in an object or array is never a verdict);
    // one that does not is prose. The first top-level verdict object wins.
    std::optional<boost::json::value> found;
    bool any_json = false;
    for (auto open = text.find_first_of("{["); open != std::string_view::npos && !found;) {
        boost::json::stream_parser p;
        boost::system::error_code ec;
        const auto used = p.write_some(text.data() + open, text.size() - open, ec);
        if (ec || !p.done()) {
            open = text.find_first_of("{[", open + 1);
            continue;
        }
        auto value = p.release();
        any_json = any_json || value.is_object();
        if (is_verdict_object(value)) {
            found = std::move(value);
        }
        open = text.find_first_of("{[", open + used);
    }
    if (!found) {
        if (!any_json) {
            return std::unexpected(std::format("no JSON object in the judge's answer: \"{}\"",
                                               first_line(trim(text))));
        }
        return std::unexpected("judge answer has no \"verdict\": \"met\" | \"not_met\"");
    }
    const auto& obj = found->get_object();
    const auto* verdict = obj.if_contains("verdict");
    Verdict v;
    v.met = verdict->get_string() == "met";
    if (const auto* gaps = obj.if_contains("gaps"); gaps != nullptr && gaps->is_array()) {
        for (const auto& g : gaps->get_array()) {
            if (g.is_string() && !g.get_string().empty()) {
                v.gaps.emplace_back(g.get_string());
            }
        }
    }
    // Missing `progress` leaves the decision to the evidence fingerprint alone.
    const auto* progress = obj.if_contains("progress");
    v.progress = progress == nullptr || !progress->is_bool() || progress->get_bool();
    if (!v.met && v.gaps.empty()) {
        v.gaps.emplace_back("The judge found the goal not met but named no gap: re-check every "
                            "done-when item against a command run in this session.");
    }
    return v;
}

// ---- command log -----------------------------------------------------------------------------

void CommandLog::record(CommandRecord record) {
    std::scoped_lock lock(mu_);
    records_.push_back(std::move(record));
}

void CommandLog::note_change() {
    std::scoped_lock lock(mu_);
    ++epoch_;
}

std::uint64_t CommandLog::epoch() const {
    std::scoped_lock lock(mu_);
    return epoch_;
}

std::vector<CommandRecord> CommandLog::last(std::size_t n) const {
    std::scoped_lock lock(mu_);
    auto from = records_.size() > n ? records_.size() - n : 0;
    return {records_.begin() + static_cast<std::ptrdiff_t>(from), records_.end()};
}

std::size_t CommandLog::size() const {
    std::scoped_lock lock(mu_);
    return records_.size();
}

std::optional<int> bash_exit_code(std::string_view result) {
    if (!result.starts_with("exit=")) {
        return std::nullopt;
    }
    result.remove_prefix(5);
    int code = 0;
    auto [end, ec] = std::from_chars(result.data(), result.data() + result.size(), code);
    if (ec != std::errc{} || end == result.data()) {
        return std::nullopt;
    }
    return code;
}

// ---- evidence --------------------------------------------------------------------------------

std::string Evidence::render() const {
    // The agent's own words, quoted line by line: a heading or a ledger-like row in them can
    // never pass for one of the sections below.
    std::string out = "Final message (quoted; claims in it are not evidence):\n";
    if (final_text.empty()) {
        out += "> (empty)";
    }
    for (std::string_view rest = final_text; !rest.empty();) {
        auto line = rest.substr(0, rest.find('\n'));
        rest.remove_prefix(std::min(rest.size(), line.size() + 1));
        out += "> ";
        out += line;
        out += rest.empty() ? "" : "\n";
    }
    out += "\n\nCommands run this session (cmd → exit code, last 40):\n";
    if (commands.empty()) {
        out += "(none: no command was run in this session)\n";
    }
    for (const auto& c : commands) {
        // One line per record: a multi-line command (a heredoc) cannot fake a row of its own.
        out += std::format("- [{}] {} → exit {}{}\n",
                           c.agent,
                           one_line(c.command),
                           c.exit_code,
                           c.epoch < epoch ? " (stale: files were edited after it ran)" : "");
    }
    out += "\nDiff vs the run's start commit:\n";
    out += diff_stat.empty() ? "(no changes)\n" : diff_stat + "\n";
    out += "\nPR states:\n" + pr_states + "\n";
    if (!status_yml.empty()) {
        out += "\nstatus.yml:\n" + status_yml + "\n";
    }
    return out;
}

std::uint64_t Evidence::fingerprint() const {
    auto h = fnv1a(diff_stat);
    h = fnv1a(std::to_string(diff_hash), h);
    h = fnv1a(pr_states, h);
    h = fnv1a(status_yml, h);
    // The set of outcomes, not their order: re-running the same failing checks in turn is no
    // new evidence.
    std::set<std::string> outcomes;
    for (const auto& c : commands) {
        outcomes.insert(
            std::format("{}\x1f{}\x1f{}\x1f{}", c.agent, c.command, c.exit_code, c.epoch));
    }
    for (const auto& o : outcomes) {
        h = fnv1a(o, h);
    }
    return h;
}

std::optional<fs::path> plan_status_in(std::string_view goal, const fs::path& cwd) {
    auto at = goal.find("docs/plans/");
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    // The path token is delimited by whitespace, quotes, backticks or parentheses.
    auto begin = at == 0 ? std::string_view::npos : goal.find_last_of(" \t\n`\"'(", at - 1);
    begin = begin == std::string_view::npos ? 0 : begin + 1;
    auto end = goal.find_first_of(" \t\n`\"')", at);
    auto token = goal.substr(begin, end == std::string_view::npos ? end : end - begin);
    while (!token.empty() && (token.back() == '.' || token.back() == ',' || token.back() == ':')) {
        token.remove_suffix(1);
    }
    fs::path p = token;
    if (p.is_relative()) {
        p = cwd / p;
    }
    std::error_code ec;
    auto dir = fs::is_directory(p, ec) ? p : p.parent_path();
    for (int up = 0; up < 3 && !dir.empty(); ++up, dir = dir.parent_path()) {
        if (fs::is_regular_file(dir / "status.yml", ec)) {
            return dir / "status.yml";
        }
    }
    return std::nullopt;
}

boost::asio::awaitable<std::string> EvidenceCollector::start_commit(Shell& shell, fs::path cwd) {
    auto r = co_await shell.run("git rev-parse --verify -q HEAD", cwd);
    if (r && r->exit_code == 0) {
        co_return std::string(trim(r->output));
    }
    // No HEAD yet: inside a repo the baseline is the empty tree, so commits made during the run
    // still show as changes; outside one there is no baseline.
    auto repo = co_await shell.run("git rev-parse --git-dir", cwd);
    if (!repo || repo->exit_code != 0) {
        co_return std::string{};
    }
    // The empty tree's id depends on the repo's object format (SHA-1 or SHA-256): ask git.
    auto empty = co_await shell.run("git hash-object -t tree /dev/null", std::move(cwd));
    co_return empty && empty->exit_code == 0 ? std::string(trim(empty->output)) : std::string{};
}

// GCC 14 (PR 109224) inlines Asio's awaitable frame operator new down to aligned_alloc in this
// coroutine's ramp under -O2 and then reports the frame's own operator delete as a mismatch. It
// is the pair Asio declares; the false positive is scoped to this one function, as in
// src/lol/provider/fuel.cpp.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
boost::asio::awaitable<Evidence>
EvidenceCollector::collect(std::string final_text, const CommandLog& log, std::string_view goal) {
    Evidence ev;
    ev.final_text = std::move(final_text);
    ev.commands = log.last(kEvidenceCommands);

    auto describe = [](const std::expected<ShellResult, std::string>& r) -> std::string {
        if (!r) {
            return "unavailable: " + r.error();
        }
        return std::format("unavailable: exit {}: {}", r->exit_code, first_line(trim(r->output)));
    };

    auto diff_cmd = start_commit_.empty() ? std::string("git diff --stat")
                                          : std::format("git diff --stat {}", start_commit_);
    auto diff = co_await shell_.run(diff_cmd, cwd_);
    // The content of the change, hashed: a different fix of the same line is a new attempt even
    // when its stat reads the same.
    auto full = co_await shell_.run(
        start_commit_.empty() ? std::string("git diff") : std::format("git diff {}", start_commit_),
        cwd_);
    ev.diff_hash = full && full->exit_code == 0 ? fnv1a(full->output) : 0;
    ev.epoch = log.epoch();
    // -z: raw root-relative paths (no quoting of non-ASCII); a rename or copy is `XY to\0from\0`.
    auto untracked = co_await shell_.run("git status --porcelain -z --untracked-files=all", cwd_);
    if (diff && diff->exit_code == 0) {
        ev.diff_stat = std::string(trim(diff->output));
    } else {
        ev.diff_stat = describe(diff);
    }
    if (untracked && untracked->exit_code == 0) {
        std::vector<std::string> fresh; // untracked paths, relative to the checkout's root
        std::string_view rest = untracked->output;
        while (!rest.empty()) {
            const auto record = rest.substr(0, rest.find('\0'));
            rest.remove_prefix(std::min(rest.size(), record.size() + 1));
            if (record.size() < 4) {
                continue;
            }
            if (record[0] == 'R' || record[0] == 'C' || record[1] == 'R' || record[1] == 'C') {
                rest.remove_prefix(std::min(rest.size(), rest.find('\0') + 1)); // the source
            }
            // Untracked, or staged as added: a repo with no commit yet has no diff to show them.
            if (record.starts_with("?? ") || (start_commit_.empty() && record.starts_with("A"))) {
                ev.diff_stat += std::format("\nnew file {}", one_line(record.substr(3)));
            }
            if (record.starts_with("?? ")) {
                fresh.emplace_back(record.substr(3));
            }
        }
        ev.diff_stat = std::string(trim(ev.diff_stat));
        if (!fresh.empty()) {
            // `git diff` leaves untracked files out: their contents join the hash, so editing a
            // new file is progress too. Porcelain paths are root-relative wherever lol runs.
            auto top = co_await shell_.run("git rev-parse --show-toplevel", cwd_);
            // Only the terminating newline goes: a root may end in a space.
            auto top_path =
                top && top->exit_code == 0 ? std::string_view(top->output) : std::string_view{};
            if (top_path.ends_with('\n')) {
                top_path.remove_suffix(1);
            }
            const auto root = top_path.empty() ? cwd_ : fs::path(std::string(top_path));
            for (const auto& f : fresh) {
                ev.diff_hash = fnv1a(std::to_string(entry_fingerprint(root / f)), ev.diff_hash);
                ev.diff_hash = fnv1a(f, ev.diff_hash);
            }
        }
    }

    auto prs = co_await shell_.run("command -v gh >/dev/null 2>&1 || exit 127; "
                                   "gh pr list --author @me --state all --limit 10 "
                                   "--json number,state,mergedAt,statusCheckRollup",
                                   cwd_);
    if (prs && prs->exit_code == 127) {
        ev.pr_states = "unavailable: gh is not installed";
    } else if (prs && prs->exit_code == 0) {
        ev.pr_states = std::string(trim(prs->output));
    } else {
        ev.pr_states = describe(prs);
    }

    if (auto status = plan_status_in(goal, cwd_)) {
        // Read only what lives in the checkout, checked and read through one descriptor: a
        // symlink out of it is not evidence.
        const auto rel = status->lexically_relative(cwd_);
        auto head = read_head_inside(cwd_, rel, kStatusYmlMax);
        if (head) {
            ev.status_yml = head->size > head->text.size()
                                ? std::format("{}\n[… cut at {} of {} bytes]",
                                              head->text,
                                              head->text.size(),
                                              head->size)
                                : std::move(head->text);
        } else if (head.error().kind == ContainedError::Kind::outside) {
            ev.status_yml =
                std::format("unavailable: {} resolves outside the checkout", rel.generic_string());
        } else {
            ev.status_yml = "unavailable: " + head.error().message;
        }
    }
    co_return ev;
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

// ---- judge -----------------------------------------------------------------------------------

boost::asio::awaitable<std::expected<Verdict, std::string>> Judge::judge(
    std::string_view goal, const std::vector<std::string>& done_when, const Evidence& evidence) {
    std::string items;
    for (const auto& item : done_when) {
        items += std::format("- {}\n", item);
    }
    if (items.empty()) {
        // contracts § 4 derives items with a separate call; folding it into this one saves the
        // round trip and judges the same thing.
        items = "(none recorded: derive the checkable items from the goal yourself and judge "
                "against them; name each missing one as a gap)";
    }
    auto ev = evidence.render();
    std::array vars{
        prompt::Var{"goal", goal}, prompt::Var{"done_when", items}, prompt::Var{"evidence", ev}};
    auto text = prompt::render(prompt_, vars);
    if (!text) {
        co_return std::unexpected("judge prompt: " + text.error().message);
    }
    std::vector<provider::Message> messages{user_message(std::move(*text))};
    provider::Request req;
    req.model = model_;
    req.messages = messages;
    req.max_tokens = 4096;
    provider::NullSink sink;
    auto reply = co_await provider_.stream(req, sink);
    if (!reply) {
        co_return std::unexpected("judge call failed: " + provider::describe(reply.error()));
    }
    if (reply->stop == provider::StopReason::max_tokens ||
        reply->stop == provider::StopReason::error) {
        // A cut or failed reply is no verdict, whatever object it got as far as writing.
        co_return std::unexpected(
            std::format("judge reply ended with {}", provider::to_string(reply->stop)));
    }
    co_return parse_verdict(provider::text_of(*reply));
}

std::string gaps_turn(const std::vector<std::string>& gaps) {
    std::string out = "Not done yet. Gaps:\n";
    for (const auto& g : gaps) {
        out += std::format("- {}\n", g);
    }
    out += "Continue.";
    return out;
}

// ---- ladder ----------------------------------------------------------------------------------

std::string_view Ladder::rung_text(int rung) {
    if (rung < 1 || rung > kRungs) {
        return {};
    }
    return kRungText[static_cast<std::size_t>(rung - 1)];
}

Ladder::Climb Ladder::next(const Verdict& verdict, bool progress, std::string_view last_text) {
    if (progress) {
        rung_ = 0;
        attempts_.clear();
        return Climb{gaps_turn(verdict.gaps), 0, false, {}};
    }
    attempts_.push_back(
        Attempt{rung_, verdict.gaps, std::string(first_line(trim(last_text), 400))});
    if (rung_ == kRungs) {
        std::string deferred = std::format(
            "Deferred: no progress after all {} escalation rungs. What was tried and what each "
            "proved:\n",
            kRungs);
        for (const auto& a : attempts_) {
            auto label =
                a.rung == 0 ? std::string("before escalation") : std::format("rung {}", a.rung);
            std::string gaps;
            for (const auto& g : a.gaps) {
                gaps += gaps.empty() ? g : "; " + g;
            }
            deferred += std::format("- {}: still open: {}. Agent reported: {}\n",
                                    label,
                                    gaps,
                                    a.outcome.empty() ? "(nothing)" : a.outcome);
        }
        deferred += std::format("Best hypothesis: {}",
                                attempts_.back().outcome.empty() ? "none stated"
                                                                 : attempts_.back().outcome);
        return Climb{{}, rung_, true, std::move(deferred)};
    }
    ++rung_;
    return Climb{
        gaps_turn(verdict.gaps) + "\n\n" + std::string(rung_text(rung_)), rung_, false, {}};
}

} // namespace lol::agent
