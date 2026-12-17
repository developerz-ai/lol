#include "lol/agent/judge.hpp"

#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/user_work.hpp"
#include "lol/prompt/render.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <format>
#include <map>
#include <ranges>
#include <set>
#include <span>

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

constexpr std::size_t kOutputsKept = 400; // records whose output is kept: what may still be shown
constexpr std::size_t kCommandMax = 1000;
constexpr std::size_t kArgsMax = 300;

// A cut goes where a word ends, when one does nearby: half a key is one no redaction knows.
constexpr std::size_t kWordMax = 200;

std::string_view head_of(std::string_view text, std::size_t max) {
    const auto head = utf8_prefix(text, max);
    const auto gap = head.find_last_of(" \t\n");
    return gap != std::string_view::npos && head.size() - gap <= kWordMax ? head.substr(0, gap)
                                                                          : head;
}

std::string_view tail_of(std::string_view text, std::size_t max) {
    auto tail = text.substr(text.size() - max);
    if (const auto gap = tail.find_first_of(" \t\n"); gap < kWordMax) {
        return tail.substr(gap + 1);
    }
    while (!tail.empty() && (static_cast<unsigned char>(tail.front()) & 0xC0U) == 0x80U) {
        tail.remove_prefix(1);
    }
    return tail;
}

constexpr std::string_view kGap = " … ";

std::string middle_cut(std::string text, std::size_t max) {
    if (text.size() <= max) {
        return text;
    }
    max -= std::min(max, kGap.size()); // what was cut once stays as it is
    return std::format("{}{}{}", head_of(text, max - max / 3), kGap, tail_of(text, max / 3));
}

// Each line behind a mark, so that none passes for a row or a section.
std::string quoted_output(std::string_view output) {
    std::string out;
    while (!output.empty()) {
        const auto line = output.substr(0, output.find('\n'));
        output.remove_prefix(std::min(output.size(), line.size() + 1));
        out += std::format("  | {}\n", line);
    }
    return out;
}

// Which outputs fit kEvidenceOutput: those of this request first, then of failed calls, then the
// newest.
std::vector<bool> outputs_shown(const std::vector<CommandRecord>& calls, std::size_t earlier) {
    std::vector<bool> shown(calls.size(), false);
    std::size_t left = kEvidenceOutput;
    const auto serve = [&](std::size_t from, std::size_t to, bool failed, std::size_t share) {
        for (std::size_t i = to; i-- > from;) {
            const auto size = calls[i].output.size();
            if (!shown[i] && (calls[i].exit_code != 0) == failed && size > 0 && size <= left &&
                size <= share) {
                left -= size;
                share -= size;
                shown[i] = true;
            }
        }
    };
    // Failures may take half of it: many of them must not hide what the answer rests on.
    serve(earlier, calls.size(), true, kEvidenceOutput / 2);
    serve(earlier, calls.size(), false, kEvidenceOutput);
    serve(earlier, calls.size(), true, kEvidenceOutput);
    serve(0, earlier, true, kEvidenceOutput);
    serve(0, earlier, false, kEvidenceOutput);
    return shown;
}

std::size_t command_max(std::string_view tool) {
    return tool.starts_with("bash") ? kCommandMax : kArgsMax; // also one without an exit code
}

std::uint64_t fact_of(const CommandRecord& c) {
    return fnv1a(std::format("{}\x1f{}\x1f{}\x1f{}\x1f{}\x1f{}",
                             c.agent,
                             c.tool,
                             c.command,
                             c.exit_code,
                             c.epoch,
                             c.result));
}

// The set of outcomes, not their order: re-running the same failing checks in turn is no new
// evidence.
std::uint64_t hash_of(const std::set<std::uint64_t>& facts) {
    auto h = fnv1a("");
    for (const auto fact : facts) {
        h = fnv1a(std::to_string(fact), h);
    }
    return h;
}

std::uint64_t facts_of(const std::vector<CommandRecord>& calls) {
    std::set<std::uint64_t> facts;
    for (const auto& c : calls) {
        facts.insert(fact_of(c));
    }
    return hash_of(facts);
}

// Reading and searching; everything else did something.
bool only_looked(const CommandRecord& record) {
    static constexpr std::array<std::string_view, 7> kLooking{
        "read", "grep", "glob", "web", "skill", "todo", "pr"};
    if (record.tool == "mcp") { // `command` is the call's arguments as compact JSON
        return !record.command.contains(R"("action":"call")");
    }
    return std::ranges::find(kLooking, record.tool) != kLooking.end();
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

// One path that differs from the start commit, and its line in the evidence.
struct Change {
    std::string path;
    std::string line;
};

constexpr std::size_t kChangesShown = 200;
constexpr std::size_t kUserWorkShown = 50;

// `git diff --numstat -z --no-renames`: `added\tremoved\tpath\0`, `-` for a binary file.
std::vector<Change> changes_in(std::string_view numstat) {
    std::vector<Change> out;
    while (!numstat.empty()) {
        const auto record = numstat.substr(0, numstat.find('\0'));
        numstat.remove_prefix(std::min(numstat.size(), record.size() + 1));
        const auto first = record.find('\t');
        const auto second = first == record.npos ? first : record.find('\t', first + 1);
        if (second == record.npos) {
            continue;
        }
        const auto path = record.substr(second + 1);
        out.push_back({.path = std::string(path),
                       .line = std::format("{} | +{} -{}",
                                           one_line(path),
                                           record.substr(0, first),
                                           record.substr(first + 1, second - first - 1))});
    }
    return out;
}

std::string lines_of(const std::vector<std::string>& lines, std::size_t limit) {
    std::string out;
    for (std::size_t i = 0; i < std::min(lines.size(), limit); ++i) {
        out += (i == 0 ? "" : "\n") + lines[i];
    }
    if (lines.size() > limit) {
        out += std::format("\n… and {} more", lines.size() - limit);
    }
    return out;
}

// The run's changes and the user's uncommitted work, told apart (contracts § 4). Nothing is said
// about who changed a file when that is not known.
// `dirty`: what git says is uncommitted now.
void set_apart(Evidence& ev,
               const std::vector<Change>& changes,
               const std::set<std::string>& dirty,
               const guards::UserWork& mine) {
    std::vector<std::string> run;
    if (!mine.incomplete.empty()) {
        for (const auto& c : changes) {
            run.push_back(c.line);
        }
        ev.diff_stat = lines_of(run, kChangesShown);
        ev.user_work = std::format("unknown ({}): who made which of these changes is not known",
                                   mine.incomplete);
        return;
    }
    std::map<std::string_view, bool> compared; // each file is read once
    const auto unchanged = [&mine](const guards::UserFile& file) {
        std::error_code ec;
        const auto path = mine.root / file.path;
        // A file that grew past what is ever hashed has changed: never read whole for that.
        const bool grown = fs::is_regular_file(fs::symlink_status(path, ec)) &&
                           fs::file_size(path, ec) > UserWorkLimits{}.hashed;
        return !grown && file.hash == entry_fingerprint(path);
    };
    const auto same = [&](const guards::UserFile& file) {
        const auto it = compared.find(file.path);
        return it != compared.end() ? it->second
                                    : compared.emplace(file.path, unchanged(file)).first->second;
    };
    std::set<std::string_view> changed;
    for (const auto& c : changes) {
        changed.insert(c.path);
        const auto* file = mine.find(c.path);
        if (file == nullptr) {
            run.push_back(c.line);
        } else if (file->hash && !same(*file)) {
            run.push_back(c.line + " (the user's uncommitted work was in it before the request; "
                                   "changed further since)");
        }
    }
    ev.diff_stat = lines_of(run, kChangesShown);
    std::vector<std::string> theirs;
    for (const auto& file : mine.files) {
        std::string line = "- " + one_line(file.path);
        if (!file.hash) {
            line += " (not read: whether it changed since is not known)";
        } else if (!same(file)) {
            line += changed.contains(file.path) ? " (changed further since)"
                                                : " (no longer there as it was)";
        } else if (!dirty.contains(file.path)) {
            line += " (committed since)";
        }
        theirs.push_back(std::move(line));
    }
    ev.user_work = lines_of(theirs, kUserWorkShown);
}

// docs/idea/03 § The escalation ladder, one instruction per rung.
constexpr std::array<std::string_view, Ladder::kRungs> kRungText = {
    "Escalation rung 1 of 4: the last round made no progress. Change approach: restate the "
    "problem, list your assumptions, test the weakest one first, then take a new route.",
    "Escalation rung 2 of 4: still no progress. Go deeper: build a minimal repro, bisect, read the "
    "dependency's source and issue tracker, web search the exact error, add instrumentation.",
    "Escalation rung 3 of 4: still no progress. Widen: run parallel explorers (task, role "
    "explore) on competing hypotheses, and give the stuck piece to the strongest model in the "
    "profile, of another family when one is served (task with model).",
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

    const auto* wait = obj.if_contains("wait");
    if (wait != nullptr && wait->is_bool()) {
        v.wait = !v.met && wait->get_bool();
    }
    // Missing `progress` leaves the decision to the evidence fingerprint alone. Waiting has no such
    // check: there only what was said counts.
    const auto* progress = obj.if_contains("progress");
    v.progress =
        progress != nullptr && progress->is_bool() ? progress->get_bool() : !v.wait.value_or(false);
    if (!v.met && v.gaps.empty()) {
        v.gaps.emplace_back("The judge found the goal not met but named no gap: re-check every "
                            "done-when item against a command run in this session.");
    }
    return v;
}

// ---- command log -----------------------------------------------------------------------------

std::string excerpt(std::string_view tool, std::string_view result) {
    if (result.size() <= kExcerptMax) {
        return std::string(result);
    }
    if (tool != "bash" && tool != "task") {
        const auto head = head_of(result, kExcerptMax);
        return std::format("{}\n[cut: the first {} of {} bytes]", head, head.size(), result.size());
    }
    const auto tail = tail_of(result, kExcerptMax);
    return std::format("[cut: the last {} of {} bytes]\n{}", tail.size(), result.size(), tail);
}

void CommandLog::record(CommandRecord record) {
    const auto fact =
        fact_of(record); // of the whole command: what differs in the middle is another
    // No more than the judge is ever shown: a `write` carries a whole file.
    record.command = middle_cut(one_line(record.command), command_max(record.tool));
    std::scoped_lock lock(mu_);
    facts_.insert(fact);
    records_.push_back(std::move(record));
    if (records_.size() > kOutputsKept) {
        auto& old = records_[records_.size() - kOutputsKept - 1];
        old.output = old.output.empty() ? std::string{} : std::string("[left out: no longer kept]");
    }
}

void CommandLog::begin_request() {
    std::scoped_lock lock(mu_);
    earlier_ = records_.size();
    facts_.clear();
}

std::size_t CommandLog::earlier() const {
    std::scoped_lock lock(mu_);
    return earlier_;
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

std::vector<CommandRecord> CommandLog::shown(std::size_t n) const {
    std::scoped_lock lock(mu_);
    std::vector<bool> keep(records_.size(), false);
    auto left = n;
    const auto take = [&](std::size_t from, std::size_t to, bool looked, std::size_t most) {
        for (std::size_t i = to; i-- > from && left > 0 && most > 0;) {
            if (!keep[i] && only_looked(records_[i]) == looked) {
                keep[i] = true;
                --left;
                --most;
            }
        }
    };
    take(earlier_, records_.size(), true, n / 4);
    take(earlier_, records_.size(), false, n);
    take(earlier_, records_.size(), true, n);
    take(0, earlier_, false, n);
    take(0, earlier_, true, n);
    std::vector<CommandRecord> out;
    for (std::size_t i = 0; i < records_.size(); ++i) {
        if (keep[i]) {
            out.push_back(records_[i]);
            out.back().earlier = i < earlier_;
        }
    }
    return out;
}

std::uint64_t CommandLog::facts() const {
    std::scoped_lock lock(mu_);
    return hash_of(facts_);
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
    if (!conversation.empty()) {
        out += "\n\nSaid before this request (quoted, the newest last; context, not the goal):\n" +
               conversation;
    }
    out += std::format("\n\nCommands run this session, and every other tool call (at most {}; "
                       "their output below them, whole unless a line says it was cut):\n",
                       kEvidenceCommands);
    if (commands.empty()) {
        out += "(none: no command was run in this session)\n";
    }
    if (left_out > 0) {
        out += std::format("({} more calls were made and are not listed)\n", left_out);
    }
    const auto shown = outputs_shown(commands, earlier);
    for (std::size_t i = 0; i < commands.size(); ++i) {
        const auto& c = commands[i];
        if (earlier > 0 && i == 0) {
            out += "From earlier requests:\n";
        }
        if (earlier > 0 && i == earlier) {
            out += "From this request:\n";
        }
        // One line per record: a multi-line command (a heredoc) cannot fake a row of its own.
        const bool bash = c.tool == "bash";
        out += std::format("- [{}] {}{}{} → {}{}\n",
                           c.agent,
                           bash ? "" : c.tool,
                           bash ? "" : " ",
                           middle_cut(one_line(c.command), command_max(c.tool)),
                           bash               ? std::format("exit {}", c.exit_code)
                           : c.exit_code == 0 ? "ok"
                                              : "failed",
                           c.epoch < epoch ? " (stale: files were edited after it ran)" : "");
        if (!shown[i]) {
            out += c.output.empty() ? "" : "  | [left out: no room]\n";
            continue;
        }
        out += quoted_output(c.output);
    }
    out += "\nDiff vs the run's start commit:\n";
    out += diff_stat.empty() ? "(no changes)\n" : diff_stat + "\n";
    if (!user_work.empty()) {
        out += "\nUncommitted before the request started (the user's, no part of this run):\n";
        out += user_work + "\n";
    }
    out += "\nPR states:\n" + pr_states + "\n";
    if (!status_yml.empty()) {
        out += "\nstatus.yml (quoted):\n";
        for (std::string_view rest = status_yml; !rest.empty();) {
            const auto line = rest.substr(0, rest.find('\n'));
            rest.remove_prefix(std::min(rest.size(), line.size() + 1));
            out += std::format("> {}\n", line);
        }
    }
    if (!running.empty()) {
        out += "\nIn the background:\n";
        // The newest first when not all of their output fits.
        auto left = kEvidenceOutput / 4;
        std::vector<std::string> rows;
        for (const auto& what : running | std::views::reverse) {
            const auto head = what.substr(0, what.find('\n'));
            const auto output =
                std::string_view(what).substr(std::min(what.size(), head.size() + 1));
            const bool fits = output.size() <= left;
            left -= fits ? output.size() : 0;
            rows.push_back(std::format("- {}\n{}",
                                       one_line(head),
                                       fits ? quoted_output(output) : "  | [left out: no room]\n"));
        }
        for (const auto& row : rows | std::views::reverse) {
            out += row;
        }
    }
    return out;
}

std::uint64_t Evidence::fingerprint() const {
    auto h = fnv1a(diff_stat);
    h = fnv1a(user_work, h);
    h = fnv1a(std::to_string(diff_hash), h);
    h = fnv1a(pr_states, h);
    h = fnv1a(status_yml, h);
    h = fnv1a(std::to_string(facts.value_or(facts_of(commands))), h);
    for (const auto& what : running) { // a command that ended is news
        h = fnv1a(what, h);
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

boost::asio::awaitable<Evidence>
EvidenceCollector::collect(std::string final_text, const CommandLog& log, std::string_view goal) {
    if (start_) {
        auto start = co_await start_();
        start_commit_ = std::move(start.commit);
        user_work_ = std::move(start.user_work);
        start_ = nullptr;
    }
    Evidence ev;
    ev.final_text = std::move(final_text);
    ev.commands = log.shown(kEvidenceCommands);
    ev.left_out = log.size() - ev.commands.size();
    ev.facts = log.facts();
    ev.earlier = static_cast<std::size_t>(
        std::ranges::count_if(ev.commands, [](const CommandRecord& c) { return c.earlier; }));

    auto describe = [](const std::expected<ShellResult, std::string>& r) -> std::string {
        if (!r) {
            return "unavailable: " + r.error();
        }
        return std::format("unavailable: exit {}: {}", r->exit_code, first_line(trim(r->output)));
    };

    // Root-relative paths, whole (a `--stat` shortens them): they are looked up in the record.
    auto diff = co_await shell_.run(
        std::format("git diff --numstat -z --no-renames --no-relative {}", start_commit_), cwd_);
    // The content of the change, hashed: a different fix of the same line is a new attempt even
    // when its stat reads the same.
    auto full = co_await shell_.run(
        start_commit_.empty() ? std::string("git diff") : std::format("git diff {}", start_commit_),
        cwd_);
    ev.diff_hash = full && full->exit_code == 0 ? fnv1a(full->output) : 0;
    ev.epoch = log.epoch();
    // -z: raw root-relative paths (no quoting of non-ASCII); a rename or copy is `XY to\0from\0`.
    auto untracked = co_await shell_.run("git status --porcelain -z --untracked-files=all", cwd_);
    std::vector<Change> changes;
    std::set<std::string> dirty;
    if (diff && diff->exit_code == 0) {
        changes = changes_in(diff->output);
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
            dirty.emplace(record.substr(3));
            // Untracked, or staged as added: a repo with no commit yet has no diff to show them.
            if (record.starts_with("?? ") || (start_commit_.empty() && record.starts_with("A"))) {
                changes.push_back({.path = std::string(record.substr(3)),
                                   .line = "new file " + one_line(record.substr(3))});
            }
            if (record.starts_with("?? ")) {
                fresh.emplace_back(record.substr(3));
            }
        }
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

    if (diff && diff->exit_code == 0) {
        set_apart(ev, changes, dirty, user_work_);
    } else {
        ev.diff_stat = describe(diff);
        std::vector<std::string> theirs;
        for (const auto& file : user_work_.files) {
            theirs.push_back("- " + one_line(file.path));
        }
        ev.user_work = lines_of(theirs, kUserWorkShown);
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

// ---- judge -----------------------------------------------------------------------------------

boost::asio::awaitable<std::expected<Verdict, Failure>> Judge::judge(
    std::string_view goal, const std::vector<std::string>& done_when, const Evidence& evidence) {
    const auto shown = [this](std::string_view text) {
        return redact_ ? redact_(text) : std::string(text);
    };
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
    items = shown(items);
    const auto asked = shown(goal);
    const auto ev = shown(evidence.render());
    std::array vars{
        prompt::Var{"goal", asked}, prompt::Var{"done_when", items}, prompt::Var{"evidence", ev}};
    auto text = prompt::render(prompt_, vars);
    if (!text) {
        co_return std::unexpected(Failure{.message = "judge prompt: " + text.error().message});
    }
    std::vector<provider::Message> messages{user_message(std::move(*text))};
    provider::Request req;
    req.model = model_();
    req.messages = messages;
    req.max_tokens = 8192; // a reasoning model thinks in them first
    provider::NullSink sink;
    auto reply = co_await provider_.stream(req, sink);
    if (!reply) {
        co_return std::unexpected(failure_of(reply.error(), "judge call failed: "));
    }
    if (reply->stop == provider::StopReason::max_tokens ||
        reply->stop == provider::StopReason::error) {
        // A cut or failed reply is no verdict, whatever object it got as far as writing.
        co_return std::unexpected(Failure{
            .message = std::format("judge reply ended with {}", provider::to_string(reply->stop)),
            .cause = cause_of(reply->stop)});
    }
    co_return parse_verdict(provider::text_of(*reply)).transform_error([](std::string why) {
        return Failure{.message = std::move(why)};
    });
}

std::string gaps_turn(const std::vector<std::string>& gaps) {
    std::string out = "Not done yet. Gaps:\n";
    for (const auto& g : gaps) {
        out += std::format("- {}\n", g);
    }
    out += "Continue.";
    return out;
}

std::string not_proven(const std::vector<std::string>& gaps) {
    std::string out =
        "Not proven: the judge asked again, and since its last question nothing new came in, so "
        "the run ends here. Open:\n";
    for (const auto& g : gaps) {
        out += std::format("- {}\n", g);
    }
    out.pop_back();
    return out;
}

std::string said_before(std::span<const provider::Message> history) {
    constexpr std::size_t kAll = 6000;
    constexpr std::size_t kEach = 1500;
    std::vector<std::string> newest;
    std::size_t size = 0;
    for (const auto& message : history | std::views::reverse) {
        const auto all = provider::text_of(message);
        const auto text = trim(all);
        const bool user = message.role == provider::Role::user;
        if (text.empty() || (!user && message.role != provider::Role::assistant)) {
            continue;
        }
        std::string said = user ? "> user: " : "> agent: ";
        for (const char c : middle_cut(std::string(text), kEach)) {
            said += c == '\n' ? std::string("\n>   ") : std::string(1, c);
        }
        size += said.size();
        if (size > kAll) {
            newest.emplace_back("> [… older messages are not shown]");
            break;
        }
        newest.push_back(std::move(said));
    }
    std::string out;
    for (const auto& said : newest | std::views::reverse) {
        out += (out.empty() ? "" : "\n") + said;
    }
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
