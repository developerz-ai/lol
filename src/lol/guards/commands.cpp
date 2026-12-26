// bash, before it runs: worktree placement, git stash, pushes to the default branch, poll loops,
// GitHub text through a shell.

#include "lol/guards/by_name.hpp"
#include "lol/guards/git.hpp"
#include "lol/guards/guards.hpp"
#include "lol/guards/keeper.hpp"
#include "lol/guards/shell.hpp"
#include "lol/guards/variables.hpp"
#include "lol/tools/fs.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::guards {

namespace {

// The one text that `word` stands for in a shell in `cwd`. nullopt: only the shell knows.
std::optional<std::string>
only_text(const Variables& known, std::string_view word, const std::filesystem::path& cwd) {
    auto filled = known.filled(places_named(word, false), cwd);
    return !filled.cut && filled.values.size() == 1 ? std::optional(std::move(filled.values[0]))
                                                    : std::nullopt;
}

std::optional<Redirect>
check_worktree(const GitCall& g, const Where& where, const Variables& known) {
    if (g.sub != "worktree" || g.args.empty() || g.args.front() != "add" ||
        where.repo_root.empty()) {
        return std::nullopt;
    }
    static constexpr std::array<std::string_view, 3> kWithValue{"-b", "-B", "--reason"};
    std::optional<std::size_t> path_at;
    for (std::size_t i = 1; i < g.args.size(); ++i) {
        const auto& a = g.args[i];
        if (std::ranges::find(kWithValue, a) != kWithValue.end() && i + 1 < g.args.size()) {
            ++i;
        } else if (!a.starts_with("-") && !path_at) {
            path_at = i;
        }
    }
    if (!path_at) {
        return std::nullopt; // git itself reports the missing path
    }
    const auto& path = g.args[*path_at];
    std::filesystem::path p(only_text(known, path, g.dir).value_or(path));
    p = (p.is_absolute() ? p : g.dir / p).lexically_normal();
    // The repository this runs in (after -C). Another repository's own layout is its business:
    // lol only knows where this one keeps its worktrees.
    if (!under(g.dir, where.repo_root)) {
        return std::nullopt;
    }
    const auto home = (where.repo_root / ".claude" / "worktrees").lexically_normal();
    if (under(p, home) && p != home) {
        return std::nullopt;
    }
    const auto name = p.filename().empty() ? std::string("work") : p.filename().string();
    // The same call with only the destination moved: the repository (-C), start point, -b/-B and
    // flags are kept, every word re-quoted, the destination absolute.
    std::string suggestion = "git";
    auto append = [&suggestion](std::string_view w) { suggestion += " " + shell_word(w); };
    if (g.dir != where.cwd.lexically_normal()) {
        append("-C");
        append(g.dir.string());
    }
    append("worktree");
    append("add");
    // The destination first (git takes options after it), then every other word in order.
    append((home / name).string());
    for (std::size_t i = 1; i < g.args.size(); ++i) {
        if (i != *path_at) {
            append(g.args[i]);
        }
    }
    return Redirect{std::format(
        "refused: worktrees live under {}/ (sibling or elsewhere checkouts are never cleaned up). "
        "Run instead: {}",
        home.string(),
        suggestion)};
}

std::optional<Redirect> check_stash(const GitCall& g, const Where& where) {
    // Reading the stack takes nothing from it, and `create` makes a commit beside it.
    if (g.sub != "stash" ||
        (!g.args.empty() &&
         (g.args.front() == "list" || g.args.front() == "show" || g.args.front() == "create"))) {
        return std::nullopt;
    }
    return Redirect{std::format(
        "refused: git stash is one global stack shared by every agent in this checkout; another "
        "agent's pop would take your changes. To run something on the code as it was: `mkdir -p "
        "{0} && git archive HEAD | tar -x -C {0}`, and run it there. To put your changes aside: "
        "commit them on a branch (or use a worktree under .claude/worktrees/ for a second "
        "branch).",
        shell_word((where.scratch / "base").string()))};
}

std::optional<Redirect> check_push(const GitCall& g, const Where& where) {
    if (g.sub != "push") {
        return std::nullopt;
    }
    bool deleting = false; // -d, --delete: every ref named goes
    bool force_flag = false;
    bool every_branch = false; // --all, --branches, --mirror: local main is pushed too
    bool mirror = false;
    Words positional;
    for (std::size_t i = 0; i < g.args.size(); ++i) {
        const auto& a = g.args[i];
        if (a == "--force" || a.starts_with("--force-with-lease") || a == "--force-if-includes") {
            force_flag = force_flag || a != "--force-if-includes";
        } else if ((a == "-o" || a == "--push-option" || a == "--repo" || a == "--receive-pack" ||
                    a == "--exec") &&
                   i + 1 < g.args.size()) {
            ++i;
        } else if (a == "--delete") {
            deleting = true;
        } else if (a == "--all" || a == "--branches" || a == "--mirror") {
            every_branch = true;
            mirror = mirror || a == "--mirror";
        } else if (a.starts_with("--")) {
            continue;
        } else if (a.starts_with("-") && a.size() > 1) {
            const auto letters = std::string_view(a).substr(1);
            if (std::ranges::all_of(letters, [](char c) {
                    return std::isalpha(static_cast<unsigned char>(c)) != 0;
                })) {
                force_flag = force_flag || letters.contains('f');
                deleting = deleting || letters.contains('d');
            }
        } else {
            positional.push_back(a);
        }
    }
    // HEAD of the checkout the command runs in: a worktree's branch is not the main checkout's.
    const auto here = checkout_of(g.dir);
    const auto& root = here.empty() ? where.repo_root : here;
    const auto current = read_head_branch(root);
    const auto shared = [known = origin_default_branch(root)](std::string_view branch) {
        return branch == "main" || branch == "master" || (!known.empty() && branch == known);
    };
    auto target_of = [&current](std::string_view spec) {
        const auto colon = spec.find(':');
        std::string_view t = colon == std::string_view::npos ? spec : spec.substr(colon + 1);
        if (t.starts_with("refs/heads/")) {
            t.remove_prefix(11);
        }
        return t == "HEAD" ? current : std::string(t);
    };
    for (std::size_t i = 1; i < positional.size(); ++i) {
        const std::string_view spec = positional[i];
        if ((deleting || spec.starts_with(':')) && shared(target_of(spec))) {
            return Redirect{std::format(
                "refused: this push deletes {} on the remote, the shared default branch. Delete "
                "a feature branch by name; the default branch stays.",
                target_of(spec))};
        }
    }
    std::vector<std::string> forced_targets;
    if (mirror || (force_flag && every_branch)) {
        // --mirror force-updates and deletes remote refs by design, -f or not; --all/--branches
        // with -f push every local branch, the default included
        forced_targets.emplace_back("main");
    } else if (positional.size() <= 1) {
        if (force_flag) {
            forced_targets.push_back(current);
        }
    } else {
        for (std::size_t i = 1; i < positional.size(); ++i) {
            std::string_view spec = positional[i];
            const bool plus = spec.starts_with('+');
            if (plus) {
                spec.remove_prefix(1);
            }
            if (force_flag || plus) {
                forced_targets.push_back(target_of(spec));
            }
        }
    }
    for (const auto& t : forced_targets) {
        if (shared(t)) {
            return Redirect{std::format(
                "refused: force-push to {} rewrites the shared default branch. Push your work to a "
                "feature branch and open a PR; if history must change, revert with a new commit.",
                t)};
        }
    }
    return std::nullopt;
}

// A poll loop in the foreground: `while …; do sleep N; done`, `watch`. In the background it waits
// for nobody; a `for` ends with its list (`$(seq 1 30)`, `1 2 3`), a `while read` with its input.
std::optional<Redirect> check_poll(const Parsed& parsed, bool background) {
    static constexpr std::string_view kAdvice =
        "refused: this poll loop may never end, and nobody watches it. Run the command you wait "
        "for with until:\"<regex>\" (the call returns at the first line that matches; the "
        "command keeps running), or this loop with background:true (lol wakes you when it exits). "
        "With an end of its own it runs as it is: `for i in $(seq 1 30); do … && break; sleep 1; "
        "done`. A server: `curl -sS --retry 20 --retry-delay 1 --retry-connrefused <url>`.";
    if (background) {
        return std::nullopt;
    }
    enum class Loop : std::uint8_t { quiet, sleeps, bounded };
    std::vector<Loop> loops; // one per open loop
    for (std::size_t at = 0; at < parsed.commands.size(); ++at) {
        const auto& w = parsed.commands[at];
        const auto i = command_index(w);
        const std::span before(w.begin(), w.begin() + static_cast<std::ptrdiff_t>(i));
        if (i < w.size() && basename(w[i]) == "watch" &&
            !std::ranges::contains(before, "timeout")) {
            return Redirect{std::string(kAdvice)};
        }
        // Only the word in command position counts (behind do/then/!/env…): `echo for sleep done`
        // is an echo, not a loop.
        const auto word = i < w.size() ? basename(w[i]) : std::string_view();
        if (std::ranges::contains(before, "while") || std::ranges::contains(before, "until")) {
            // `while sleep 5; do …`: the condition itself is the sleep
            loops.push_back(word == "sleep"  ? Loop::sleeps
                            : word == "read" ? Loop::bounded
                                             : Loop::quiet);
        } else if (word == "for") {
            // `for ((;;))` has no end: no first command between its brackets.
            const bool endless = i + 1 == w.size() && (at + 1 == parsed.commands.size() ||
                                                       parsed.commands[at + 1].empty() ||
                                                       !is_assignment(parsed.commands[at + 1][0]));
            loops.push_back(endless ? Loop::quiet : Loop::bounded);
        } else if (word == "sleep") { // also for the loops around this one
            std::ranges::replace(loops, Loop::quiet, Loop::sleeps);
        } else if (!loops.empty() && word == "done") {
            if (loops.back() == Loop::sleeps) {
                return Redirect{std::string(kAdvice)};
            }
            loops.pop_back();
        }
    }
    return std::nullopt;
}

// What a gh command would publish: its title and body, as given or in the file it names.
struct PublicText {
    std::string text;     // given in the call itself
    std::string filed;    // of the file it names
    std::string unread;   // a file or standard input lol cannot read, and why
    bool expands = false; // the shell would expand something in it
    bool title = false;
    bool body = false;
};

// Reads the title and body flags of one gh command.
class PublicTextReader {
public:
    PublicTextReader(const Parsed& parsed,
                     std::size_t at,
                     std::span<const Where> places,
                     const Variables& known)
        : parsed_(parsed), at_(at), words_(parsed.commands[at]), places_(places), known_(known) {}

    // `flags` carry text, `files` name a file with it; the words from `from` on.
    PublicText options(std::size_t from,
                       std::span<const std::string_view> flags,
                       std::span<const std::string_view> files) {
        for (std::size_t k = from; k < words_.size(); ++k) {
            if (const auto text = first_value(k, flags)) {
                const bool title = text->flag == "--title" || text->flag == "-t";
                (title ? out_.title : out_.body) = true;
                add(text->text, text->expands);
            } else if (const auto file = first_value(k, files)) {
                read(file->text, file->expands);
            }
        }
        return std::move(out_);
    }

    // `gh api … -f body=…`: the one field of it that is prose for people.
    PublicText api_body(std::size_t from) {
        static constexpr std::array<std::string_view, 4> kFields{
            "--field", "-F", "--raw-field", "-f"};
        constexpr std::string_view kBody = "body=";
        for (std::size_t k = from; k < words_.size(); ++k) {
            const auto field = first_value(k, kFields);
            if (!field || !field->text.starts_with(kBody)) {
                continue;
            }
            const auto value = field->text.substr(kBody.size());
            const bool typed = field->flag == "--field" || field->flag == "-F";
            if (typed && value.starts_with('@')) {
                read(value.substr(1), field->expands);
            } else {
                add(value, field->expands);
            }
        }
        return std::move(out_);
    }

private:
    struct Value {
        std::string_view flag;
        std::string text;
        bool expands = false;
    };

    // `--flag value`, `--flag=value`, `-f value`, `-fvalue`, `-f=value` at `k`, moved to its end.
    std::optional<Value> first_value(std::size_t& k,
                                     std::span<const std::string_view> flags) const {
        const auto& expands = parsed_.expands[at_];
        for (const auto flag : flags) {
            const std::string_view a = words_[k];
            if (a == flag && k + 1 < words_.size()) {
                ++k;
                return Value{
                    .flag = flag, .text = words_[k], .expands = expands[k - 1] || expands[k]};
            }
            if (a.size() > flag.size() && a.starts_with(flag) &&
                (flag.size() == 2 || a[flag.size()] == '=')) {
                const auto rest = a.substr(flag.size());
                return Value{.flag = flag,
                             .text = std::string(rest.substr(rest.starts_with('=') ? 1 : 0)),
                             .expands = expands[k]};
            }
        }
        return std::nullopt;
    }

    void add(std::string_view text, bool expands) {
        out_.expands = out_.expands || expands;
        out_.text += text;
        out_.text += '\n';
    }

    void read(const std::string& file, bool expands) {
        out_.body = true;
        std::string why;
        if (!found(file, expands, why) && out_.unread.empty()) {
            out_.unread = std::format("lol could not read {} ({})", file, why);
        }
    }

    // Reads what `file` may hold when gh opens it. False: there is none, for the reason in `why`.
    bool found(const std::string& file, bool expands, std::string& why) {
        if (file == "-") {
            // Any other standard input (`<<<`, `<`, a pipe) is text lol never sees.
            if (const auto* const here = here_document(parsed_, at_)) {
                add(here->body, here->expands);
            } else {
                out_.unread = "`-` is standard input, which lol can read only as a here-document";
            }
            return true;
        }
        const auto now = written_before(parsed_, at_, file);
        out_.filed += now.text;
        if (now.unseen) {
            out_.unread = std::format("{} is written earlier in this call", file);
            return true;
        }
        if (now.sure) {
            return true;
        }
        bool any = !now.text.empty();
        if (expands) {
            // `S=/tmp/x; gh pr edit 12 --body-file $S/body.md`, and `$PWD/body.md` is another file
            // in each place.
            for (const auto& place : places_) {
                const auto name =
                    file.contains('$') ? only_text(known_, file, place.cwd) : std::nullopt;
                if (!name) {
                    out_.unread = std::format("the shell expands {}", file);
                    return true;
                }
                any = found(*name, false, why) || any;
            }
            return any;
        }
        for (const auto& place : places_) {
            const auto path = place.cwd / home_path(file);
            std::error_code ec;
            if (const auto text = tools::read_file(path)) {
                any = true;
                out_.filed += *text + "\n";
            } else if (why = text.error(); std::filesystem::exists(path, ec)) {
                out_.unread = std::format("lol could not read {} ({})", file, why);
                return true;
            }
        }
        return any;
    }

    const Parsed& parsed_;
    std::size_t at_;
    const Words& words_;
    std::span<const Where> places_; // where the command may run
    const Variables& known_;
    PublicText out_;
};

// GitHub text written through a shell: `gh pr create --body "…$(…)…"` expands substitutions and
// variables inside double quotes, so command output (local paths, env values) lands in a public
// page. Text the shell leaves alone is read here first, like the text pr_write is given.
std::optional<Redirect> check_gh(const Parsed& parsed,
                                 std::size_t at,
                                 std::span<const Where> places,
                                 const Variables& variables) {
    static constexpr std::array<std::string_view, 4> kText{"--title", "-t", "--body", "-b"};
    static constexpr std::array<std::string_view, 2> kFile{"--body-file", "-F"};
    static constexpr std::array<std::string_view, 2> kComment{"--comment", "-c"};
    const auto& w = parsed.commands[at];
    const auto i = command_index(w);
    if (i + 2 >= w.size() || basename(w[i]) != "gh") {
        return std::nullopt;
    }
    const std::string_view noun = w[i + 1];
    const std::string_view verb = w[i + 2];
    const auto rest = std::span(w).subspan(i + 3);
    const auto has = [&rest](std::string_view flag) { return std::ranges::contains(rest, flag); };
    if (has("--help") || has("-h")) {
        return std::nullopt;
    }
    const bool page = noun == "pr" || noun == "issue";
    PublicTextReader reader(parsed, at, places, variables);
    PublicText said;
    if (page && (verb == "create" || verb == "edit" || verb == "comment" || verb == "review")) {
        said = reader.options(i + 3, kText, kFile);
    } else if (page && verb == "close") {
        said = reader.options(i + 3, kComment, {});
    } else if (noun == "api") {
        said = reader.api_body(i + 2);
    }
    const auto command =
        noun == "api" ? std::string("gh api … -f body=") : std::format("gh {} {}", noun, verb);
    const bool creates_pr = noun == "pr" && verb == "create";
    const auto tool =
        creates_pr ? std::string(" Best: pr_write {action: \"create\", title, body}.")
        : noun != "issue" && (verb == "comment" || verb == "review" || noun == "api")
            ? std::string(" To answer a review thread or a comment on the PR: pr_write {action: "
                          "\"reply\", replies: [{thread_id, body}]}.")
            : std::string();
    if (said.expands) {
        return Redirect{std::format(
            "not run: `{}` with `$(…)`, backticks or a variable in its text pastes local output "
            "into a public page. Write the text literally, in single quotes or as `--body-file - "
            "<<'EOF'`.{}",
            command,
            tool)};
    }
    if (!said.unread.empty()) {
        return Redirect{
            std::format("not run: `{}` puts text on a public page, and lol cannot check "
                        "it: {}. Pass `--body-file` a literal path to a readable "
                        "file, or `-` with <<'EOF'.{}",
                        command,
                        said.unread,
                        tool)};
    }
    if (creates_pr && !has("--web") &&
        (!said.title || !said.body || std::ranges::any_of(rest, [](const std::string& a) {
            return a.starts_with("--fill") || a == "-f";
        }))) {
        // --fill publishes commit messages lol never read: the user's own, made before the run.
        return Redirect{std::format("not run: `gh pr create` needs a literal `--title '…'` and "
                                    "`--body '…'` or `--body-file <file>` here, never --fill.{}",
                                    tool)};
    }
    const auto* const known = places.front().known;
    auto bad = scan_public_text(creates_pr ? said.text + said.filed : said.text, known);
    if (!bad && !creates_pr) {
        bad = scan_secrets(said.filed, known);
    }
    if (bad) {
        return Redirect{std::format("not run: the text of `{}` is public; {}", command, *bad)};
    }
    return std::nullopt;
}

// What is known of the line as a whole, and what reading it took so far.
struct Line {
    Variables known{};
    Runners runners{};
    Looks looks{};
};

Verdict inspect_one(const Parsed& parsed, const Where& start, Line& whole, int depth) {
    constexpr int kDeepest = 3;
    constexpr std::size_t kPlaces = 32; // the newest: these rules are about the repository
    const auto& known = whole.known;
    const auto& commands = parsed.commands;
    whole.runners.learn(parsed);
    // Where each command may run: `cd <literal dir>` moves there, but one that fails goes nowhere,
    // and one may not run at all: then both places count (as Keeper::change_dir).
    std::vector<Where> wheres{start};
    std::vector<Where> stayed; // where the line is, had a `cd` in the list before been skipped
    Blocks<Where> blocks;
    for (std::size_t at = 0; at < commands.size(); ++at) {
        if (at > 0 && parsed.links[at - 1] != Link::and_then) {
            wheres.insert(wheres.end(), stayed.begin(), stayed.end());
            stayed.clear();
        }
        blocks.enter(parsed, at, wheres, stayed);
        (void)keep_few(wheres, kPlaces);
        const auto& w = commands[at];
        const auto i = command_index(w);
        const Words called(w.begin() + static_cast<std::ptrdiff_t>(i), w.end());
        const auto line = i < w.size() ? inner_line(parsed, at, i) : std::string();
        // Any other command is the same in every place.
        const bool in_each = !line.empty() || !parsed.inside[at].empty() || cd_target(called) ||
                             whole.runners.calls(called) ||
                             (!called.empty() && (basename(called.front()) == "git" ||
                                                  holds_variable(called.front())));
        if (!whole.looks.take((in_each ? wheres.size() : 1) + parsed.inside[at].size() / 256)) {
            return Redirect{"not run: this line goes through more directories and shells than lol "
                            "can follow. Split it into calls of their own."};
        }
        if (const auto inside =
                parse_commands(depth < kDeepest ? parsed.inside[at] : std::string());
            !inside.commands.empty()) {
            for (const auto& where : wheres) {
                if (auto v = inspect_one(inside, where, whole, depth + 1); !allowed(v)) {
                    return v;
                }
            }
        }
        if (cd_target(called)) {
            std::vector<Where> next;
            if (cd_may_not_last(parsed, at)) {
                stayed.insert(stayed.end(), wheres.begin(), wheres.end());
                (void)keep_few(stayed, kPlaces);
            }
            for (const auto& where : wheres) {
                const auto to = cd_to(called, where.cwd);
                std::error_code ec;
                if (cd_may_be_left_out(parsed, at) || i > 0 || called.front() == "pushd" || !to ||
                    !std::filesystem::is_directory(*to, ec)) {
                    next.push_back(where);
                }
                if (to) {
                    auto moved = where;
                    moved.cwd = *to;
                    next.push_back(std::move(moved));
                }
            }
            wheres = std::move(next);
            continue;
        }
        if (auto r = check_gh(parsed, at, wheres, known)) {
            return *r;
        }
        const auto inner = parse_commands(depth < kDeepest ? line : std::string());
        const auto called_by_name = depth < kDeepest ? whole.runners.called(called) : Words{};
        // `timeout 60 bash -c 'until …; do sleep 1; done'` has an end.
        const bool bounded = std::ranges::contains(std::span(w).first(i), "timeout");
        for (const auto& where : std::span(wheres).first(in_each ? wheres.size() : 0)) {
            if (!inner.commands.empty()) {
                auto there = where;
                there.background = there.background || bounded;
                if (auto v = inspect_one(inner, there, whole, depth + 1); !allowed(v)) {
                    return v;
                }
            }
            const auto held = [&](std::string_view word) { return known.filled(word, where.cwd); };
            auto anew = depth < kDeepest ? by_name(called, line, blocks.in_function(), held).lines
                                         : Words{};
            anew.insert(anew.end(), called_by_name.begin(), called_by_name.end());
            for (const auto& again : anew) {
                if (auto v = inspect_one(parse_commands(again), where, whole, depth + 1);
                    !allowed(v)) {
                    return v;
                }
            }
            const auto g = git_call(w, where.cwd);
            if (!g) {
                continue;
            }
            for (auto r : {check_worktree(*g, where, known),
                           check_stash(*g, where),
                           check_push(*g, where)}) {
                if (r) {
                    return *r;
                }
            }
        }
    }
    if (auto r = check_poll(parsed, start.background)) {
        return *r;
    }
    return Allow{};
}

} // namespace

Verdict inspect_command(std::string_view command, const Where& where) {
    const auto parsed = parse_commands(command);
    Line whole;
    if (command.contains('$')) {
        whole.known.learn(parse_commands(places_named(command, false)), where.cwd);
    }
    if (auto v = inspect_one(parsed, where, whole, 0); !allowed(v) || where.user_work == nullptr) {
        return v;
    }
    return keeps_user_work(command, parsed, where, *where.user_work);
}

} // namespace lol::guards
