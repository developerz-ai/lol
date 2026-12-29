#include "lol/agent/evidence.hpp"

#include "lol/agent/change_shown.hpp"
#include "lol/agent/commands.hpp"
#include "lol/agent/context.hpp"
#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/user_work.hpp"
#include "lol/guards/guards.hpp"
#include "lol/prompt/library.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <map>
#include <ranges>
#include <set>
#include <span>

namespace lol::agent {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kSentBackShown = 12; // gaps of earlier rounds, the newest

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

bool stale(const CommandRecord& c, std::uint64_t now) {
    return c.of_tree && c.epoch < now;
}

// A plan's status.yml is a few hundred bytes; more is shown cut, never loaded whole.
constexpr std::size_t kStatusYmlMax = std::size_t{64} * 1024;

std::size_t count_of(std::string_view n) {
    std::size_t v = 0;
    (void)std::from_chars(n.data(), n.data() + n.size(), v); // `-` for a binary file: 0
    return v;
}

constexpr std::size_t kChangesShown = 200;
constexpr std::size_t kUserWorkShown = 50;
constexpr std::size_t kLeftOutNamed = 40; // files of the change there was no room for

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
        const auto added = record.substr(0, first);
        const auto removed = record.substr(first + 1, second - first - 1);
        out.push_back({.path = std::string(path),
                       .line = std::format("{} | +{} -{}", one_line(path), added, removed),
                       .added = count_of(added),
                       .removed = count_of(removed)});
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
// `dirty`: what git says is uncommitted now. What lol itself prints into (`own`) is in `changes`
// no more; the user's list says what it is.
void set_apart(Evidence& ev,
               const std::vector<Change>& changes,
               const std::set<std::string>& dirty,
               const guards::UserWork& mine,
               const OwnOutput& own) {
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
        // Each row says what the comparison came to: a row without words was taken for an open
        // question, and the agent sent to check files it never touched.
        std::string line = "- " + one_line(file.path);
        if (own.holds(mine.root / file.path)) {
            line += " (lol's own output)";
        } else if (!file.hash) {
            line += " (too big to compare)";
        } else if (!same(file)) {
            line += changed.contains(file.path) ? " (changed further since)"
                                                : " (no longer there as it was)";
        } else if (!dirty.contains(file.path)) {
            line += " (committed since)";
        } else {
            line += " (unchanged since)";
        }
        theirs.push_back(std::move(line));
    }
    ev.user_work = lines_of(theirs, kUserWorkShown);
}

// The checkout's top: paths git reports are relative to it, wherever lol runs.
boost::asio::awaitable<fs::path> top_of(Shell& shell, const fs::path& cwd) {
    auto top = co_await shell.run("git rev-parse --show-toplevel", cwd);
    // Only the terminating newline goes: a root may end in a space.
    auto path = top && top->exit_code == 0 ? std::string_view(top->output) : std::string_view{};
    if (path.ends_with('\n')) {
        path.remove_suffix(1);
    }
    co_return path.empty() ? cwd : fs::path(std::string(path));
}

// A number into a running hash, without a string on the heap.
std::uint64_t mix(std::uint64_t value, std::uint64_t hash) {
    std::array<char, 20> digits{};
    const auto end = std::to_chars(digits.begin(), digits.end(), value).ptr;
    return fnv1a(std::string_view(digits.data(), static_cast<std::size_t>(end - digits.data())),
                 hash);
}

bool null_oid(std::string_view oid) {
    return !oid.empty() && oid.find_first_not_of('0') == std::string_view::npos;
}

// A test file by its name or a directory it is in.
bool test_path(std::string_view path) {
    const auto name = path.substr(path.rfind('/') + 1);
    for (const std::string_view dir : {"test/", "tests/", "spec/", "__tests__/", "testdata/"}) {
        if (path.starts_with(dir) || path.contains(std::string("/") + std::string(dir))) {
            return true;
        }
    }
    return name.starts_with("test_") || name.contains("_test.") || name.contains(".test.") ||
           name.contains("_spec.") || name.contains(".spec.") || name.contains("Test.");
}

} // namespace

namespace {

// Per call the fact about it, if any. A fact is about its own run alone: another of the same line
// may be of another worktree. What it says is not shown as current beside a newer run of the line
// of which nothing is known, as of one that is at work in the background: it has none before it
// ends.
std::vector<const CheckFact*> trees_of(const std::vector<CommandRecord>& calls,
                                       const std::vector<CheckFact>& checks) {
    std::vector<const CheckFact*> out(calls.size(), nullptr);
    for (const auto& check : checks) {
        const auto line = shown_call("bash", check.command);
        std::vector<std::size_t> own;
        for (std::size_t i = 0; i < calls.size(); ++i) {
            const auto& call = calls[i];
            if (call.tool.starts_with("bash") && call.command == line &&
                CallRef{.agent = call.agent, .id = call.id} == check.call) {
                own.push_back(i);
            }
        }
        // Several, where a provider counts its ids anew in each reply: the newest that ended is
        // meant, and of one in the background that is not known.
        if (own.size() == 1 || (!own.empty() && calls[own.back()].tool == "bash")) {
            out[own.back()] = &check;
        }
    }
    std::set<std::string_view> unknown; // the lines of such newer runs
    for (std::size_t i = calls.size(); i-- > 0;) {
        if (!calls[i].tool.starts_with("bash")) {
            continue;
        }
        if (out[i] == nullptr) {
            unknown.insert(calls[i].command);
        } else if (out[i]->tree == CheckFact::Tree::same && unknown.contains(calls[i].command)) {
            out[i] = nullptr;
        }
    }
    return out;
}

std::string tree_mark(const CheckFact& check) {
    switch (check.tree) {
    case CheckFact::Tree::same:
        return " (on the files as they are now)";
    case CheckFact::Tree::changed:
        return std::format(" (stale: changed since: {})", one_line(check.detail));
    case CheckFact::Tree::unknown:
        break;
    }
    return std::format(" (not known whether the files are the same: {})", one_line(check.detail));
}

} // namespace

bool Evidence::changed() const {
    return !data.empty() || (!diff_stat.empty() && !diff_stat.starts_with("unavailable: "));
}

std::string Evidence::render() const {
    // What a later round repeats comes first and what it changes last (the final message), so two
    // rounds share a cached prefix.
    std::string out;
    if (!conversation.empty()) {
        out += "Said before this request (quoted, the newest last; context, not the goal):\n" +
               conversation + "\n\n";
    }
    out += std::format("Commands run this session, and every other tool call (at most {}; "
                       "their output below them, whole unless a line says that lol shortened or "
                       "left out its copy: the agent had all of it; which calls came in one "
                       "reply is not shown):\n",
                       kEvidenceCommands);
    if (commands.empty()) {
        out += "(none: no command was run in this session)\n";
    }
    if (left_out > 0) {
        out += std::format("({} more calls were made and are not listed)\n", left_out);
    }
    const auto shown = outputs_shown(commands, earlier);
    const auto trees = trees_of(commands, checks);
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
        out += std::format("- {}[{}] {}{}{} → {}{}\n",
                           c.seq > 0 ? std::format("#{} ", c.seq) : std::string{},
                           c.agent,
                           bash ? "" : c.tool,
                           bash ? "" : " ",
                           middle_cut(one_line(c.command), command_max(c.tool)),
                           bash               ? std::format("exit {}", c.exit_code)
                           : c.exit_code == 0 ? "ok"
                                              : "failed",
                           trees[i] != nullptr ? tree_mark(*trees[i])
                           : stale(c, epoch)   ? " (stale: files were edited after it ran)"
                                               : "");
        if (!shown[i]) {
            out += c.output.empty() ? "" : "  | [left out: no room]\n";
            continue;
        }
        out += quoted_output(c.output);
    }
    if (!proofs.empty()) {
        out += "\nProved earlier in this run (kept whatever the list above shows; stale when "
               "files were edited after it ran), with what came back:\n";
        // What came back is the proof (a health check's body): shown, the newest first when it
        // does not all fit.
        auto room = kEvidenceOutput / 4;
        std::vector<bool> fits(proofs.size(), false);
        for (std::size_t i = proofs.size(); i-- > 0;) {
            const auto bytes = proofs[i].call.output.size();
            fits[i] = bytes <= room;
            room -= fits[i] ? bytes : 0;
        }
        for (std::size_t i = 0; i < proofs.size(); ++i) {
            const auto& p = proofs[i];
            const auto& c = p.call;
            out += std::format("- item \"{}\": #{} [{}] {}{} → {}{}\n",
                               one_line(p.item),
                               c.seq,
                               c.agent,
                               c.tool == "bash" ? "" : c.tool + " ",
                               middle_cut(one_line(c.command), command_max(c.tool)),
                               c.tool == "bash"   ? std::format("exit {}", c.exit_code)
                               : c.exit_code == 0 ? "ok"
                                                  : "failed",
                               stale(c, epoch) ? " (stale: files were edited after it ran)" : "");
            if (!c.output.empty()) {
                out += fits[i] ? quoted_output(c.output) : "  | [left out: no room]\n";
            }
        }
    }
    out += "\nDiff vs the run's start commit:\n";
    out += diff_stat.empty() ? "(no changes)\n" : diff_stat + "\n";
    if (!size.empty()) {
        out += size + "\n";
    }
    if (!change.empty()) {
        out += "\nWhat the run changed in them (its new tests by name):\n" + change;
    }
    if (!loosened.empty()) {
        out += "\nChecks this run changed (lol compared them):\n" + loosened + "\n";
    }
    if (!hosts.empty()) {
        out += "\n" + hosts + "\n";
    }
    if (!data.empty()) {
        out += "\nData files in the checkout, also ones git ignores, that changed while the run "
               "worked (lol compared them):\n" +
               data + "\n";
    }
    if (!unpushed.empty()) {
        out += "\n" + unpushed + "\n";
    }
    if (!user_work.empty()) {
        out += "\nUncommitted before the request started (the user's, set apart: lol compared each "
               "with how it was, so none needs checking):\n";
        out += user_work + "\n";
    }
    if (!ledger.empty()) {
        out += "\nThis run's PRs, as its own tools reported them:\n" + ledger + "\n";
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
    if (!sent_back.empty()) {
        // Each verdict is a request of its own: a judge that does not know what it asked for
        // before asks for it again in other words.
        out += "\nGaps you sent back before in this run (the agent worked on them since):\n";
        const auto from = sent_back.size() - std::min(sent_back.size(), kSentBackShown);
        for (const auto& gap : sent_back | std::views::drop(from)) {
            out += std::format("- {}\n", middle_cut(one_line(gap), kArgsMax));
        }
    }
    // The agent's own words, quoted line by line: a heading or a ledger-like row in them can
    // never pass for one of the sections above.
    out += "\nFinal message (quoted; claims in it are not evidence):\n";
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
    return out;
}

std::uint64_t Evidence::work() const {
    auto h = mix(diff_hash, fnv1a(diff_stat));
    for (const auto& p : proofs) {
        h = mix(p.call.seq, fnv1a(p.item, h));
    }
    return h;
}

std::uint64_t Evidence::fingerprint() const {
    auto h = fnv1a(diff_stat);
    h = fnv1a(user_work, h);
    h = fnv1a(std::to_string(diff_hash), h);
    h = fnv1a(pr_states, h);
    h = fnv1a(status_yml, h);
    h = fnv1a(std::to_string(facts.value_or(facts_of(commands))), h);
    h = fnv1a(ledger, h);
    h = fnv1a(loosened, h);
    h = fnv1a(hosts, h);
    h = fnv1a(data, h);
    h = fnv1a(unpushed, h);
    for (const auto& p : proofs) {
        h = fnv1a(std::format("{}\x1f{}", p.item, p.call.seq), h);
    }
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

RawDiff read_raw_diff(std::string_view raw) {
    RawDiff out{.hash = fnv1a("raw"), .unhashed = {}, .links = {}};
    // `:<mode> <mode> <src> <dst> <status>\0<path>\0`
    while (!raw.empty()) {
        const auto meta = raw.substr(0, raw.find('\0'));
        raw.remove_prefix(std::min(raw.size(), meta.size() + 1));
        const auto path = raw.substr(0, raw.find('\0'));
        raw.remove_prefix(std::min(raw.size(), path.size() + 1));
        out.hash = fnv1a(path, fnv1a(meta, out.hash));
        std::array<std::string_view, 5> fields{};
        std::size_t n = 0;
        for (auto rest = meta; n < fields.size() && !rest.empty();) {
            const auto word = rest.substr(0, rest.find(' '));
            fields[n++] = word;
            rest.remove_prefix(std::min(rest.size(), word.size() + 1));
        }
        // Not in the index yet: the work tree has the content. A deletion has none.
        if (n == fields.size() && null_oid(fields[3]) && !fields[4].starts_with('D')) {
            (fields[1] == "120000" ? out.links : out.unhashed).push_back(path);
        }
    }
    return out;
}

std::vector<HashBatch> hash_object_batches(std::span<const std::string_view> paths) {
    constexpr std::string_view kHead = "printf '%s\\n'";
    constexpr std::string_view kTail = " | git hash-object --stdin-paths";
    std::vector<HashBatch> out;
    std::string batch;
    std::size_t first = 0; // of the open batch
    const auto close = [&](std::size_t end) {
        if (!batch.empty()) {
            out.push_back(
                {std::move(batch) + std::string(kTail), paths.subspan(first, end - first)});
            batch.clear();
        }
    };
    for (std::size_t i = 0; i < paths.size(); ++i) {
        const auto path = paths[i];
        // --stdin-paths reads lines, drops a carriage return at the end of one, and takes a quote
        // in front for git's own quoting: such a path goes alone.
        if (path.contains('\n') || path.ends_with('\r') || path.starts_with('"')) {
            close(i);
            out.push_back({"git hash-object -- " + shell_quote(path), paths.subspan(i, 1)});
            continue;
        }
        if (!batch.empty() && batch.size() + path.size() + 4 + kTail.size() > kHashBatch) {
            close(i);
        }
        if (batch.empty()) {
            batch = kHead;
            first = i;
        }
        batch += ' ' + shell_quote(path);
    }
    close(paths.size());
    return out;
}

ChangeSize change_size(std::string_view numstat, std::size_t top) {
    ChangeSize out;
    auto changes = changes_in(numstat);
    if (changes.empty()) {
        return out;
    }
    out.files = changes.size();
    for (const auto& c : changes) {
        out.added += c.added;
        out.removed += c.removed;
        out.tests += test_path(c.path) ? 1U : 0U;
    }
    out.text = std::format("Size: {} files, +{} -{} ({} lines changed); test files: {} of {} ({}%)",
                           out.files,
                           out.added,
                           out.removed,
                           out.added + out.removed,
                           out.tests,
                           out.files,
                           out.tests * 100 / out.files);
    if (changes.size() <= top) {
        return out;
    }
    std::ranges::stable_sort(
        changes, std::greater{}, [](const Change& c) { return c.added + c.removed; });

    struct Dir {
        std::size_t files = 0;
        std::size_t added = 0;
        std::size_t removed = 0;
    };

    std::map<std::string, Dir> dirs;
    for (const auto& c : changes | std::views::drop(top)) {
        const auto slash = c.path.rfind('/');
        auto& d = dirs[slash == std::string::npos ? std::string(".") : c.path.substr(0, slash)];
        ++d.files;
        d.added += c.added;
        d.removed += c.removed;
    }
    std::vector<std::pair<std::string, Dir>> ranked(dirs.begin(), dirs.end());
    std::ranges::stable_sort(
        ranked, std::greater{}, [](const auto& d) { return d.second.added + d.second.removed; });
    constexpr std::size_t kDirsShown = 40;
    out.text += std::format("\nThe other {} files, by directory:", changes.size() - top);
    for (const auto& [dir, d] : ranked | std::views::take(kDirsShown)) {
        out.text +=
            std::format("\n  {}/ | {} files +{} -{}", one_line(dir), d.files, d.added, d.removed);
    }
    if (ranked.size() > kDirsShown) {
        out.text += std::format("\n  … and {} more directories", ranked.size() - kDirsShown);
    }
    return out;
}

std::string pr_query(std::span<const int> numbers) {
    std::string fields;
    for (const auto n : numbers.first(std::min(numbers.size(), kPrsPerQuery))) {
        fields += std::format(
            " p{0}: pullRequest(number: {0}) {{ number state mergedAt headRefOid "
            "commits(last: 1) {{ nodes {{ commit {{ statusCheckRollup {{ contexts(first: 100) "
            "{{ nodes {{ ... on CheckRun {{ name conclusion }} ... on StatusContext {{ context "
            "state }} }} }} }} }} }} }} }}",
            n);
    }
    // gh fills {owner} and {repo} from the checkout's remote.
    return std::format("command -v gh >/dev/null 2>&1 || exit 127; gh api graphql -F "
                       "owner='{{owner}}' -F name='{{repo}}' -f query='query($owner: String!, "
                       "$name: String!) {{ repository(owner: $owner, name: $name) {{{} }} }}'",
                       fields);
}

namespace {

// What the checks on a PR's last commit came to: `checks: 3 passed, 1 skipped, 1 pending, 1
// failing (ci)`, `checks: none`. Pending, missing and skipped never read as passing: a skipped
// or neutral check ran nothing.
std::string check_summary(const boost::json::object& pr) {
    static constexpr std::array<std::string_view, 7> kFailed{"FAILURE",
                                                             "TIMED_OUT",
                                                             "CANCELLED",
                                                             "ACTION_REQUIRED",
                                                             "STARTUP_FAILURE",
                                                             "ERROR",
                                                             "STALE"};
    static constexpr std::array<std::string_view, 2> kSkipped{"NEUTRAL", "SKIPPED"};
    std::size_t passed = 0;
    std::size_t skipped = 0;
    std::size_t pending = 0;
    std::vector<std::string> failed;
    boost::system::error_code ec;
    const auto* history = pr.if_contains("commits");
    const auto* nodes = history != nullptr ? history->find_pointer("/nodes", ec) : nullptr;
    const auto* commits = nodes != nullptr ? nodes->if_array() : nullptr;
    for (const auto& node : commits != nullptr ? *commits : boost::json::array{}) {
        const auto* contexts = node.find_pointer("/commit/statusCheckRollup/contexts/nodes", ec);
        if (contexts == nullptr || !contexts->is_array()) {
            continue;
        }
        for (const auto& c : contexts->get_array()) {
            const auto* o = c.if_object();
            if (o == nullptr) {
                continue;
            }
            // A check run has a conclusion once it completed; a status context has a state.
            const auto verdict = string_arg(*o, "conclusion") + string_arg(*o, "state");
            if (std::ranges::contains(kFailed, std::string_view(verdict))) {
                failed.push_back(string_arg(*o, "name") + string_arg(*o, "context"));
            } else if (verdict == "SUCCESS") {
                ++passed;
            } else if (std::ranges::contains(kSkipped, std::string_view(verdict))) {
                ++skipped;
            } else {
                ++pending; // queued, in progress, expected
            }
        }
    }
    if (passed == 0 && skipped == 0 && pending == 0 && failed.empty()) {
        return "checks: none";
    }
    std::string names;
    for (const auto& f : failed | std::views::take(8)) {
        names += (names.empty() ? "" : ", ") + f;
    }
    if (failed.size() > 8) {
        names += std::format(" and {} more", failed.size() - 8);
    }
    return std::format("checks: {} passed, {} skipped, {} pending, {} failing{}",
                       passed,
                       skipped,
                       pending,
                       failed.size(),
                       names.empty() ? std::string{} : " (" + names + ")");
}

} // namespace

std::expected<std::vector<std::string>, std::string> pr_state_lines(std::string_view answer) {
    boost::system::error_code ec;
    const auto v = boost::json::parse(answer, ec);
    if (ec) {
        return std::unexpected(std::format("gh answered no JSON: {}", ec.message()));
    }
    const auto* repo = v.find_pointer("/data/repository", ec);
    if (repo == nullptr || !repo->is_object()) {
        return std::unexpected(std::string("gh answered no repository"));
    }
    std::vector<std::pair<int, std::string>> rows;
    for (const auto& [alias, pr] : repo->get_object()) {
        const auto* o = pr.if_object();
        if (o == nullptr) {
            rows.emplace_back(0, std::format("{}: not found", std::string_view(alias).substr(1)));
            continue;
        }
        const auto merged = string_arg(*o, "mergedAt");
        const auto number = o->contains("number") ? o->at("number").to_number<int>() : 0;
        rows.emplace_back(number,
                          std::format("#{} {}{} head={} {}",
                                      number,
                                      string_arg(*o, "state"),
                                      merged.empty() ? "" : " merged=" + merged,
                                      string_arg(*o, "headRefOid").substr(0, 12),
                                      check_summary(*o)));
    }
    std::ranges::sort(rows);
    std::vector<std::string> out;
    for (auto& [n, row] : rows) {
        out.push_back(std::move(row));
    }
    return out;
}

boost::asio::awaitable<std::string> EvidenceCollector::pr_states(const std::vector<PrEntry>& prs,
                                                                 const CommandLog& log) {
    if (prs.empty() && !log.reached_forge()) {
        co_return "unknown: lol saw no push and no PR of this run, and does not see what a script "
                  "does";
    }
    if (prs.empty()) {
        // A shell line may have opened one behind the ledger's back.
        const auto list = co_await shell_.run(
            "command -v gh >/dev/null 2>&1 || exit 127; "
            "gh pr list --author @me --state all --limit 10 "
            "--json number,state,mergedAt,headRefName,headRefOid,statusCheckRollup --jq "
            R"jq('.[] | "#\(.number) \(.state) \(.headRefName) \(.mergedAt // "")")jq"
            R"jq( + " head=\(.headRefOid[:12]) checks: " + ([.statusCheckRollup[]? | )jq"
            R"jq([.conclusion, .state, .status] | map(select((. // "") != ""))[0]] | )jq"
            R"jq(group_by(.) | map("\(length) \(.[0])") | join(", "))')jq",
            cwd_);
        if (list && list->exit_code == 0 && !list->truncated) {
            co_return "(lol recorded no PR of this run; your newest 10)\n" +
                std::string(trim(list->output));
        }
        // No forge serves a path: a judge that is not told so sends the run to look at its CI.
        const auto remotes = co_await shell_.run("git remote -v", cwd_);
        if (remotes && remotes->exit_code == 0) {
            if (const auto remote = Remote::from(remotes->output); remote.host.empty()) {
                co_return std::format("none: {}, so there is no PR and no CI",
                                      remote.name.empty()
                                          ? "this repository has no remote"
                                          : remote.name + " is a repository by path");
            }
        }
        if (list && list->exit_code == 127) {
            co_return "unavailable: gh is not installed";
        }
        co_return !list ? "unavailable: " + list.error()
                        : std::format("unavailable: exit {}: {}",
                                      list->exit_code,
                                      list->truncated ? std::string_view("output cut")
                                                      : first_line(trim(list->output)));
    }
    std::vector<int> numbers;
    for (const auto& e : prs) {
        numbers.push_back(e.number);
    }
    std::string out;
    std::size_t shown = 0;
    bool cut = false;
    const auto add = [&out, &cut](std::string_view row) {
        constexpr std::size_t kNotice = 64; // the room of the line that says what was left out
        cut = cut || out.size() + row.size() + 1 + kNotice > kPrStatesMax;
        if (!cut) {
            out += row;
            out += '\n';
        }
        return !cut;
    };
    for (std::size_t from = 0; from < numbers.size() && !cut; from += kPrsPerQuery) {
        const auto batch = std::span(numbers).subspan(from);
        auto answer = co_await shell_.run(pr_query(batch), cwd_);
        if (answer && answer->exit_code == 127) {
            co_return "unavailable: gh is not installed";
        }
        std::expected<std::vector<std::string>, std::string> lines =
            !answer             ? std::unexpected(answer.error())
            : answer->truncated ? std::unexpected(std::string("gh printed more than lol reads"))
            : answer->exit_code != 0
                ? std::unexpected(std::format(
                      "exit {}: {}", answer->exit_code, first_line(trim(answer->output))))
                : pr_state_lines(answer->output);
        if (!lines) {
            const auto asked = batch.first(std::min(batch.size(), kPrsPerQuery));
            add(std::format(
                "PRs #{} to #{}: unavailable: {}", asked.front(), asked.back(), lines.error()));
            continue;
        }
        for (const auto& line : *lines) {
            shown += add(line) ? 1U : 0U;
        }
    }
    if (cut) {
        out += std::format("[cut: {} of {} PRs shown]\n", shown, numbers.size());
    }
    if (out.ends_with('\n')) {
        out.pop_back();
    }
    co_return out;
}

boost::asio::awaitable<std::uint64_t> EvidenceCollector::blob_hash(
    std::span<const std::string_view> paths, fs::path top, std::uint64_t hash) {
    auto h = hash;
    for (const auto& batch : hash_object_batches(paths)) {
        auto blobs = co_await shell_.run(batch.command, top);
        if (blobs && blobs->exit_code == 0 && !blobs->truncated) {
            h = fnv1a(blobs->output, h);
            continue;
        }
        // One path git cannot hash (it went, or is no file) stops its batch: only that batch's
        // paths go one by one, so an edit to the others still counts. What git says about a
        // failure is hashed too.
        for (const auto path : batch.paths) {
            const std::array one{path};
            for (const auto& single : hash_object_batches(one)) {
                auto blob = co_await shell_.run(single.command, top);
                h = fnv1a(blob ? blob->output : blob.error(), fnv1a(path, h));
            }
        }
    }
    co_return h;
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
    ev.proofs = log.proofs();
    ev.no_browser = log.no_browser();
    ev.earlier = static_cast<std::size_t>(
        std::ranges::count_if(ev.commands, [](const CommandRecord& c) { return c.earlier; }));

    auto describe = [](const std::expected<ShellResult, std::string>& r) -> std::string {
        if (!r) {
            return "unavailable: " + r.error();
        }
        return std::format("unavailable: exit {}: {}", r->exit_code, first_line(trim(r->output)));
    };

    // A probe whose output went past the shell's cap: what was hashed or listed is its start.
    const auto cut = [](const std::expected<ShellResult, std::string>& r) {
        return r && r->truncated;
    };
    // Root-relative paths, whole (a `--stat` shortens them): they are looked up in the record.
    auto diff = co_await shell_.run(
        std::format("git diff --numstat -z --no-renames --no-relative {}", start_commit_), cwd_);
    // Blob ids, not the diff: a different fix of the same line is a new attempt even when its stat
    // reads the same, and a 10 MB diff is a few bytes per file here (09 § 2).
    auto raw = co_await shell_.run(
        std::format("git diff --raw -z --no-renames --no-abbrev --no-relative {}", start_commit_),
        cwd_);
    ev.epoch = log.epoch();
    ev.began = log.began();
    // Paths git reports are relative to the checkout's top, wherever lol runs.
    std::optional<fs::path> top;
    if (diff && diff->exit_code == 0) {
        // All of it, not the rows shown: a change past the 200th file is progress too.
        ev.diff_hash = fnv1a(diff->output, ev.diff_hash);
    }
    if (raw && raw->exit_code == 0) {
        const auto read = read_raw_diff(raw->output);
        ev.diff_hash = mix(read.hash, ev.diff_hash);
        if (!read.unhashed.empty() || !read.links.empty()) {
            top = co_await top_of(shell_, cwd_);
        }
        if (!read.unhashed.empty()) { // an edit that keeps the line count is progress too
            ev.diff_hash = co_await blob_hash(read.unhashed, top.value_or(cwd_), ev.diff_hash);
        }
        for (const auto link : read.links) { // a retargeted link is progress, never followed
            std::error_code ec;
            const auto target = fs::read_symlink(top.value_or(cwd_) / link, ec);
            ev.diff_hash = fnv1a(ec ? ec.message() : target.native(), fnv1a(link, ev.diff_hash));
        }
    }
    // -z: raw root-relative paths (no quoting of non-ASCII); a rename or copy is `XY to\0from\0`.
    auto untracked = co_await shell_.run("git status --porcelain -z --untracked-files=all", cwd_);
    std::vector<Change> changes;
    std::set<std::string> dirty;
    const OwnOutput own;
    if (diff && diff->exit_code == 0) {
        changes = changes_in(diff->output);
        const auto size = change_size(diff->output, kChangesShown);
        ev.size = size.text;
        if (changes.size() > kChangesShown) { // the biggest first; the rest by directory
            std::ranges::stable_sort(
                changes, std::greater{}, [](const Change& c) { return c.added + c.removed; });
        }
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
                                   .line = "new file " + one_line(record.substr(3)),
                                   .untracked = record.starts_with("??")});
            }
            if (record.starts_with("?? ")) {
                fresh.emplace_back(record.substr(3));
            }
        }
        if (!fresh.empty()) {
            // `git diff` leaves untracked files out: their contents join the hash, so editing a
            // new file is progress too.
            if (!top) {
                top = co_await top_of(shell_, cwd_);
            }
            // Their content is hashed by git on the shell's pool, never read here: a 2 GB file
            // costs the agent's strand nothing. A link is its target's name; a link is never
            // followed, and anything else (a socket) is its name alone.
            std::vector<std::string_view> files;
            for (const auto& f : fresh) {
                std::error_code ec;
                const auto path = top.value_or(cwd_) / f;
                if (own.holds(path)) {
                    // It grows with every line lol prints: hashed, no round would ever bring
                    // "no new fact", and a run that is stuck would go on.
                    std::erase_if(changes, [&f](const Change& c) { return c.path == f; });
                    continue;
                }
                ev.diff_hash = fnv1a(f, ev.diff_hash);
                const auto status = fs::symlink_status(path, ec);
                if (fs::is_symlink(status)) {
                    ev.diff_hash = fnv1a(fs::read_symlink(path, ec).native(), ev.diff_hash);
                } else if (fs::is_regular_file(status)) {
                    files.emplace_back(f);
                }
            }
            ev.diff_hash = co_await blob_hash(files, top.value_or(cwd_), ev.diff_hash);
        }
    }

    if (diff && diff->exit_code == 0) {
        set_apart(ev, changes, dirty, user_work_, own);
    } else {
        ev.diff_stat = describe(diff);
        std::vector<std::string> theirs;
        for (const auto& file : user_work_.files) {
            theirs.push_back("- " + one_line(file.path));
        }
        ev.user_work = lines_of(theirs, kUserWorkShown);
    }
    ev.change = co_await change_of(changes, top.value_or(cwd_));
    for (const auto* probe : {&diff, &raw, &untracked}) {
        if (cut(*probe)) {
            // Said, never silent: a change past the cap is neither listed nor hashed.
            ev.diff_stat += "\n[cut: git printed more than lol reads; changes past that point are "
                            "not shown and do not count as progress]";
            break;
        }
    }

    const auto prs = own_prs();
    for (const auto& e : prs) {
        ev.ledger += (ev.ledger.empty() ? "" : "\n") + ledger_line(e);
    }
    ev.pr_states = co_await pr_states(prs, log);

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

boost::asio::awaitable<std::vector<std::string>>
EvidenceCollector::there_before(std::vector<std::string> files) {
    std::string command = "git ls-tree -z --name-only --full-tree " + start_commit_ + " --";
    for (const auto& file : files) {
        command += " " + shell_quote(file);
    }
    const auto listed = co_await shell_.run(std::move(command), cwd_);
    if (listed && listed->exit_code == 0) {
        std::set<std::string, std::less<>> committed;
        for (const auto name : std::views::split(listed->output, '\0')) {
            committed.emplace(std::string_view(name));
        }
        std::erase_if(files, [&](const std::string& file) {
            return !committed.contains(file) && user_work_.find(file) == nullptr;
        });
    }
    co_return files;
}

boost::asio::awaitable<std::string> EvidenceCollector::change_of(const std::vector<Change>& changes,
                                                                 std::filesystem::path top) {
    if (!user_work_.incomplete.empty()) {
        co_return std::string{}; // whose change it is, is not known
    }
    // About twice what there is room for is read: first what changed in files that were there, then
    // new ones, of each the small ones first.
    constexpr std::size_t kLineBytes = 40;
    constexpr std::size_t kRead = 2 * kChangeShown;

    struct Mine {
        const Change* change = nullptr;
        std::uintmax_t bytes = 0; // of a new file; else about what its diff takes
    };

    std::vector<Mine> mine;
    std::vector<std::string> left_out;
    for (const auto& change : changes) {
        if (user_work_.find(change.path) != nullptr) {
            continue;
        }
        if (guards::env_file(change.path)) { // the judge may be another provider
            left_out.push_back(
                std::format("--- {}: left out, it may hold secrets", one_line(change.path)));
            continue;
        }
        std::error_code ec;
        const auto size = change.untracked ? fs::file_size(top / change.path, ec) : 0;
        mine.push_back({.change = &change,
                        .bytes = change.untracked ? (ec ? 0 : size)
                                                  : (change.added + change.removed) * kLineBytes});
    }
    std::ranges::stable_sort(
        mine, {}, [](const Mine& m) { return std::pair(m.change->untracked, m.bytes); });
    std::string command = "git -c core.quotePath=false diff --no-color --no-ext-diff --no-renames "
                          "--no-relative -D -U2 " +
                          start_commit_ + " --";
    std::string fresh;
    bool ask = false;
    std::uintmax_t taken = 0;
    std::size_t files = 0;
    for (const auto& [change, bytes] : mine) {
        if (taken + bytes > kRead || files == kChangesShown) {
            left_out.push_back(std::format("--- {}{}: left out, no room",
                                           one_line(change->path),
                                           change->untracked ? " (new)" : ""));
            continue;
        }
        taken += bytes;
        ++files;
        if (!change->untracked) {
            command += " " + shell_quote(":(top,literal)" + change->path);
            ask = true;
            continue;
        }
        // Read from the one descriptor that was checked: a link out of the checkout is not
        // followed.
        const auto head = read_head_inside(top, change->path, kChangeShown);
        if (!head || head->size > head->text.size()) {
            left_out.push_back(std::format("--- {} (new): left out, {}",
                                           one_line(change->path),
                                           head ? "no room" : "not read"));
        } else if (head->text.contains('\0')) {
            left_out.push_back(std::format("--- {} (new) (binary)", one_line(change->path)));
        } else {
            fresh += new_file_diff(one_line(change->path), head->text);
        }
    }
    if (ask) {
        const auto diff = co_await shell_.run(std::move(command), cwd_);
        if (!diff || diff->exit_code != 0) {
            left_out.insert(
                left_out.begin(),
                std::format("(git does not show the rest: {})",
                            diff ? first_line(diff->output) : std::string_view(diff.error())));
        } else {
            fresh.insert(0, diff->output);
        }
    }
    const auto rest = lines_of(left_out, kLeftOutNamed);
    co_return change_shown(fresh) + rest + (rest.empty() ? "" : "\n");
}

boost::asio::awaitable<bool>
EvidenceCollector::has_commits(std::filesystem::path checkout,
                               const std::vector<std::string>& commits) {
    std::string command;
    for (const auto& commit : commits) {
        command += std::format("{}git merge-base --is-ancestor {} HEAD",
                               command.empty() ? "" : " && ",
                               shell_quote(commit));
    }
    const auto asked = co_await shell_.run(std::move(command), std::move(checkout));
    co_return asked && asked->exit_code == 0;
}

boost::asio::awaitable<std::string> EvidenceCollector::diff_of(std::vector<std::string> files) {
    // Each file has its own share: one cut away would read as one that git does not have.
    const auto share = std::clamp(
        24'000 / std::max<std::size_t>(files.size(), 1), std::size_t{1000}, std::size_t{6000});
    std::string command = "git diff --no-color --no-ext-diff -U1 " + start_commit_ + " --";
    for (const auto& file : files) {
        command += " " + shell_quote(":(top,literal)" + file);
    }
    const auto diff = co_await shell_.run(std::move(command), cwd_);
    if (!diff || diff->exit_code != 0) {
        co_return std::format("(git does not show it: {})",
                              diff ? first_line(diff->output) : std::string_view(diff.error()));
    }
    std::string out;
    for (std::string_view rest = diff->output; !rest.empty();) {
        const auto next = rest.find("\ndiff --git ");
        const auto part = rest.substr(0, next == rest.npos ? rest.size() : next + 1);
        out += part.size() <= share ? std::string(part)
                                    : std::format("{}\n[cut]\n", utf8_prefix(part, share));
        rest.remove_prefix(part.size());
    }
    co_return out;
}

std::string said_before(const provider::Messages& history) {
    constexpr std::size_t kAll = 6000;
    constexpr std::size_t kEach = 1500;
    const auto prompts = prompt::Library::builtin();
    std::vector<std::string> newest;
    std::size_t size = 0;
    for (const auto& message : history | std::views::reverse) {
        const bool user = message.role == provider::Role::user;
        auto all = provider::text_of(message);
        if (user) { // a command's prompt alone is longer than what is shown of a message
            all = without_prompts(std::move(all), prompts);
        }
        const auto text = trim(all);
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

} // namespace lol::agent
