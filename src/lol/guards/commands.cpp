// bash, before it runs: worktree placement, git stash, pushes to the default branch, poll loops,
// GitHub text through a shell.

#include "lol/config/project.hpp"
#include "lol/guards/by_name.hpp"
#include "lol/guards/git.hpp"
#include "lol/guards/guards.hpp"
#include "lol/guards/keeper.hpp"
#include "lol/guards/push.hpp"
#include "lol/guards/shell.hpp"
#include "lol/guards/variables.hpp"
#include "lol/guards/xargs_line.hpp"
#include "lol/tools/fs.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <ranges>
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

// `w`, a `git worktree add`; `expands`: which of its words the shell fills in (Parsed::expands).
std::optional<Redirect> check_worktree(Words w,
                                       const std::vector<bool>& expands,
                                       const Where& where,
                                       const Variables& known) {
    bool sure = true; // the words are what git gets
    for (std::size_t k = 0; k < w.size(); ++k) {
        if (expands[k]) {
            auto text = only_text(known, w[k], where.cwd);
            sure = sure && text;
            w[k] = std::move(text).value_or(w[k]);
        }
    }
    const auto g = git_call(w, where.cwd);
    if (!g || g->sub != "worktree" || g->args.empty() || g->args.front() != "add" ||
        where.repo_root.empty()) {
        return std::nullopt;
    }
    static constexpr std::array<std::string_view, 3> kWithValue{"-b", "-B", "--reason"};
    std::optional<std::size_t> path_at;
    for (std::size_t i = 1; i < g->args.size(); ++i) {
        const auto& a = g->args[i];
        if (std::ranges::find(kWithValue, a) != kWithValue.end() && i + 1 < g->args.size()) {
            ++i;
        } else if (!a.starts_with("-") && !path_at) {
            path_at = i;
        }
    }
    if (!path_at) {
        return std::nullopt; // git itself reports the missing path
    }
    std::filesystem::path p(g->args[*path_at]);
    p = (p.is_absolute() ? p : g->dir / p).lexically_normal();
    // The repository this runs in (after -C). Another repository's own layout is its business:
    // lol only knows where this one keeps its worktrees.
    if (!under(g->dir, where.repo_root)) {
        return std::nullopt;
    }
    const auto home = (where.repo_root / ".claude" / "worktrees").lexically_normal();
    if (under(p, home) && p != home) {
        return std::nullopt;
    }
    // Its name, as far as it is known: of `../x-$(date +%s)` the `x`, of `$(mktemp -d)` none.
    auto name = p.filename().string();
    name.resize(std::min(name.find_first_of("$`*?["), name.size()));
    name.resize(name.find_last_not_of("-_.") + 1);
    if (name.empty() || ("/" + name).starts_with(kNewPlace)) {
        name = "work";
    }
    const auto place = shell_word((home / name).string());
    // The same call with only the destination moved: the repository (-C), start point, -b/-B and
    // flags are kept, every word re-quoted, the destination absolute.
    std::string suggestion = "git";
    auto append = [&suggestion](std::string_view word) { suggestion += " " + shell_word(word); };
    if (g->dir != where.cwd.lexically_normal()) {
        append("-C");
        append(g->dir.string());
    }
    append("worktree");
    append("add");
    // The destination first (git takes options after it), then every other word in order.
    suggestion += " " + place;
    for (std::size_t i = 1; i < g->args.size(); ++i) {
        if (i != *path_at) {
            append(g->args[i]);
        }
    }
    return Redirect{std::format(
        "refused: worktrees live under {}/ (sibling or elsewhere checkouts are never cleaned up). "
        "{}",
        home.string(),
        sure ? "Run instead: " + suggestion
             : std::format("Run the same command with {} as the destination.", place))};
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
                if (!name || name->starts_with(kNewPlace)) {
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

// The lines of a here-document, without the one that ends it.
std::string_view lines_of(const Redir& here) {
    const std::string_view body = here.body;
    const auto last =
        body.substr(0, body.find_last_not_of('\n') + 1).rfind('\n') + 1; // npos + 1: 0
    auto end = body.substr(last, body.find('\n', last) - last);
    end.remove_prefix(std::min(end.find_first_not_of('\t'), end.size()));
    return end == here.target ? body.substr(0, last) : body;
}

// What a `gh api graphql` line sends as its query, and not what it filters the answer by or gives a
// variable: `-f query=…`, `-F query=@-` and the body of `--input -`, which the here-document has.
std::vector<std::string> graphql_sent(std::span<const std::string> args, std::string_view input) {
    static constexpr std::array<std::string_view, 4> kField{"--raw-field", "--field", "-f", "-F"};
    constexpr std::string_view kQuery = "query=";
    std::vector<std::string> out;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view arg = args[i];
        if (arg.starts_with("--input")) {
            boost::system::error_code failed;
            const auto body = boost::json::parse(input, failed);
            const auto* const query = failed ? nullptr : body.find_pointer("/query", failed);
            out.emplace_back(query != nullptr && query->is_string()
                                 ? std::string_view(query->get_string())
                                 : input); // no JSON that can be read: all of it
            continue;
        }
        const auto* const option = std::ranges::find_if(
            kField, [arg](std::string_view name) { return arg.starts_with(name); });
        if (option == kField.end()) {
            continue;
        }
        auto value = arg.substr(option->size());
        if (value.empty()) {
            value = ++i < args.size() ? std::string_view(args[i]) : value;
        } else {
            value.remove_prefix(value.starts_with('=') ? 1 : 0);
        }
        if (value.starts_with(kQuery)) {
            value.remove_prefix(kQuery.size());
            out.emplace_back(value == "@-" ? input : value);
        }
    }
    return out;
}

// What a `gh` line merges. A number is given only where it is known whose it is.
struct Merged {
    std::string_view pr{}; // "7"; "": only the shell, or the branch, says which
    std::string repo{};    // as its address has it, `o/r`; "": gh takes its own
};

bool is_number(std::string_view text) {
    return !text.empty() && text.find_first_not_of("0123456789") == std::string_view::npos;
}

// The words of an address between its slashes, its host first when it has one.
struct Address {
    bool has_host = false;
    std::vector<std::string_view> parts{};
};

Address address_of(std::string_view text) {
    Address out;
    const auto scheme = text.find("://");
    out.has_host = scheme != text.npos;
    text.remove_prefix(out.has_host ? scheme + 3 : 0);
    for (const auto part : text.substr(0, text.find_first_of("?#")) | std::views::split('/')) {
        if (!part.empty()) {
            out.parts.emplace_back(part);
        }
    }
    return out;
}

// `o/r`, with its host where that is not the `usual` one.
std::string repo_at(const Address& address,
                    std::string_view owner,
                    std::string_view name,
                    std::string_view usual) {
    const auto repo = std::format("{}/{}", owner, name);
    return address.has_host && address.parts[0] != usual
               ? std::format("{}/{}", address.parts[0], repo)
               : repo;
}

// What `gh pr merge <which>` merges: a number, `https://github.com/o/r/pull/7/files`, or a branch.
Merged merged_by_name(std::string_view which) {
    const auto there = address_of(which);
    if (const auto& at = there.parts;
        there.has_host && at.size() > 4 && at[3] == "pull" && is_number(at[4])) {
        return {.pr = at[4], .repo = repo_at(there, at[1], at[2], "github.com")};
    }
    which.remove_prefix(which.starts_with('#') ? 1 : 0);
    return {.pr = is_number(which) ? which : std::string_view()};
}

// What a PUT to `endpoint` merges, `repos/o/r/pulls/7/merge`, also with its host. nullopt: nothing.
// Read from its end: a repository can be called `pulls`, and the shell may fill in what is before.
std::optional<Merged> merged_by_endpoint(std::string_view endpoint) {
    const auto there = address_of(endpoint);
    const auto& at = there.parts;
    const auto n = at.size();
    if (n < 3 || at[n - 1] != "merge" || at[n - 3] != "pulls") {
        return std::nullopt;
    }
    const auto owner = n < 6 ? std::string_view() : at[n - 5];
    const auto name = n < 6 ? std::string_view() : at[n - 4];
    const bool is_own = (owner == "{owner}" && name == "{repo}") ||
                        (owner == ":owner" && name == ":repo"); // gh fills them in
    const auto is_open = [](std::string_view word) {
        return word.contains('$') || word.contains('{') || word.starts_with(':');
    };
    if (n < 6 || at[n - 6] != "repos" || (!is_own && (is_open(owner) || is_open(name)))) {
        return Merged{}; // in a repository that only the shell knows, or GitHub by its number
    }
    return Merged{.pr = is_number(at[n - 2]) ? at[n - 2] : std::string_view(),
                  .repo = is_own ? std::string() : repo_at(there, owner, name, "api.github.com")};
}

// What a `gh` line merges, by its words behind `gh`. nullopt: nothing. `input`: the here-document
// it reads.
std::optional<Merged> merged_by(std::span<const std::string> args, std::string_view input) {
    // Of `gh pr merge` and of `gh api`.
    static constexpr auto kWithValue = std::to_array<std::string_view>({"-R",
                                                                        "--repo",
                                                                        "-b",
                                                                        "--body",
                                                                        "-F",
                                                                        "--body-file",
                                                                        "-t",
                                                                        "--subject",
                                                                        "-A",
                                                                        "--author-email",
                                                                        "--match-head-commit",
                                                                        "-X",
                                                                        "--method",
                                                                        "-f",
                                                                        "--raw-field",
                                                                        "--field",
                                                                        "-H",
                                                                        "--header",
                                                                        "--input",
                                                                        "-q",
                                                                        "--jq",
                                                                        "--template",
                                                                        "--hostname",
                                                                        "-p",
                                                                        "--preview",
                                                                        "--cache"});
    std::vector<std::string_view> named; // the words that are no option, nor the value of one
    std::vector<std::string_view> options;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (std::ranges::contains(kWithValue, args[i])) {
            ++i;
        } else {
            (args[i].starts_with('-') ? options : named).emplace_back(args[i]);
        }
    }
    if (named.size() > 1 && named[0] == "pr" && named[1] == "merge") {
        // These take one back, or ask how.
        static constexpr std::array<std::string_view, 3> kNone{"--disable-auto", "--help", "-h"};
        if (std::ranges::find_first_of(options, kNone) != options.end()) {
            return std::nullopt;
        }
        return merged_by_name(named.size() > 2 ? named[2] : std::string_view());
    }
    if (named.empty() || named[0] != "api") {
        return std::nullopt;
    }
    // By its call, `mergePullRequest (input: …)`: a comment or a filter may have the name too.
    static constexpr std::array<std::string_view, 3> kMutations{
        "mergePullRequest", "enablePullRequestAutoMerge", "enqueuePullRequest"};
    const auto mutates = [](std::string_view text) {
        return std::ranges::any_of(kMutations, [text](std::string_view name) {
            for (auto at = text.find(name); at != std::string_view::npos;
                 at = text.find(name, at + 1)) {
                const auto next = text.find_first_not_of(" \t\r\n,", at + name.size());
                if (next != std::string_view::npos && text[next] == '(') {
                    return true;
                }
            }
            return false;
        });
    };
    if (std::ranges::contains(named, "graphql")) {
        return std::ranges::any_of(graphql_sent(args, input), mutates) ? std::optional(Merged{})
                                                                       : std::nullopt;
    }
    std::string method;
    for (std::size_t i = 0; i < args.size(); ++i) {
        for (const std::string_view option : {"-X", "--method"}) {
            if (args[i] == option && i + 1 < args.size()) {
                method = args[i + 1];
            } else if (args[i].starts_with(option)) {
                method = args[i].substr(option.size() + (args[i][option.size()] == '=' ? 1 : 0));
            }
        }
    }
    std::ranges::transform(method, method.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c)); // gh does, too
    });
    if (method != "PUT") { // a GET asks whether it is merged
        return std::nullopt;
    }
    for (const auto word : named) {
        if (auto merged = merged_by_endpoint(word)) {
            return merged;
        }
    }
    return std::nullopt;
}

// `gh pr merge` merges all the same past a red check, an open thread or changes requested, where no
// rule of the branch stands against it.
// `dir`: the checkout of another repository that the line goes to; empty: of none.
Redirect use_pr_write(std::string_view pr, std::string_view dir, const Where& where) {
    const auto scratch = where.scratch.string();
    return Redirect{std::format(
        "not run: merge a PR with pr_write {{action: \"merge\", pr: {}{}}}, not in the shell: it "
        "looks at the checks, the review and the base first, then merges (squash; `method` for "
        "another way). A red check or an open thread only the user merges past, with a command "
        "that its refusal names. {}",
        pr.empty() ? "<number>" : pr,
        dir.empty() ? std::string() : std::format(", dir: \"{}\"", dir),
        dir.empty()
            ? std::format("For a PR of another repository add `dir`, a checkout of it (none "
                          "here: clone it into {} first).",
                          scratch)
            : std::format("`dir` is a checkout of the PR's repository: with none here, "
                          "clone it into {} first.",
                          scratch))};
}

// The checkout of another repository that a `gh` line with the words `args` goes to, by the
// repository in the PR's address (`repo`), the one it names or the `cd` in front of it. Empty: to
// none that is known.
std::string other_checkout(std::string_view repo,
                           std::span<const std::string> before,
                           std::span<const std::string> args,
                           std::span<const Where> places,
                           const std::filesystem::path& home) {
    const auto of = [](std::string_view name) { return std::format("<a checkout of {}>", name); };
    if (!repo.empty()) {
        return of(repo);
    }
    constexpr std::string_view kRepo = "GH_REPO=";
    for (const std::string_view word : before) {
        if (word.starts_with(kRepo)) {
            return of(word.substr(kRepo.size()));
        }
    }
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view arg = args[i];
        if ((arg == "-R" || arg == "--repo") && i + 1 < args.size()) {
            return of(args[i + 1]);
        }
        if (arg.starts_with("--repo=")) {
            return of(arg.substr(arg.find('=') + 1));
        }
        if (arg.starts_with("-R") && arg.size() > 2) {
            return of(arg.substr(arg[2] == '=' ? 3 : 2));
        }
    }
    std::error_code ec;
    const auto here = std::filesystem::weakly_canonical(home, ec);
    for (const auto& place : places) {
        if (const auto top = config::repo_root(place.cwd); top && *top != here) {
            return top->string();
        }
    }
    return {};
}

// Where the programs stand that the one at `at` of `w` starts: `xargs -n1 gh`, `find … -exec gh`,
// `heavy --mb 900 gh`.
std::vector<std::size_t> started_by(const Words& w, std::size_t at) {
    static constexpr std::array<std::string_view, 3> kRunners{"parallel", "heavy", "watch"};
    static constexpr std::array<std::string_view, 4> kExec{"-exec", "-execdir", "-ok", "-okdir"};
    const auto name = basename(w[at]);
    auto next = at + 1;
    if (name == "xargs") {
        return {next +
                XargsLine(Words(w.begin() + static_cast<std::ptrdiff_t>(next), w.end())).program};
    }
    std::vector<std::size_t> out;
    if (name == "find") {
        for (; next < w.size(); ++next) {
            if (std::ranges::contains(kExec, w[next])) {
                out.push_back(next + 1);
            }
        }
    } else if (std::ranges::contains(kRunners, name)) {
        // Whether an option has its value behind it, as `--mb 900` and `--label lol` do, is the
        // program's to know: what stands there is a start, and what stands behind that. Only an
        // `echo` is no value.
        while (next < w.size() && w[next].starts_with('-')) {
            out.push_back(++next);
            const bool value =
                next < w.size() && !w[next].starts_with('-') && basename(w[next]) != "echo";
            next += value ? 1U : 0U;
        }
        out.push_back(next);
    }
    return out;
}

// A `gh` that merges a PR, from word `from` of command `at` on: the one that runs there, or that
// it starts.
std::optional<Redirect> check_merge(const Parsed& parsed,
                                    std::size_t at,
                                    std::span<const Where> places,
                                    const Where& start,
                                    std::size_t from = 0) {
    const auto& w = parsed.commands[at];
    const auto i =
        from + command_index(Words(w.begin() + static_cast<std::ptrdiff_t>(from), w.end()));
    if (i >= w.size()) {
        return std::nullopt;
    }
    if (basename(w[i]) == "gh") {
        const auto* const input = here_document(parsed, at);
        const auto args = std::span(w).subspan(i + 1);
        const auto merged =
            merged_by(args, input == nullptr ? std::string_view() : lines_of(*input));
        if (!merged) {
            return std::nullopt;
        }
        const auto dir =
            other_checkout(merged->repo, std::span(w).first(i), args, places, start.repo_root);
        return use_pr_write(merged->pr, dir, start);
    }
    for (const auto k : started_by(w, i)) {
        if (auto r = check_merge(parsed, at, places, start, std::min(k, w.size()))) {
            return r;
        }
    }
    if (from > 0) { // a shell that nothing starts is read as a line (inspect_one)
        // `parallel 'gh pr merge {}'` is one word, and a shell's line too.
        const auto inner = parse_commands(w[i].contains(' ') ? w[i] : inner_line(parsed, at, i));
        for (std::size_t n = 0; n < inner.commands.size(); ++n) {
            if (auto r = check_merge(inner, n, places, start)) {
                return r;
            }
        }
    }
    return std::nullopt;
}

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
    if (const auto bad = scan_public_text(said.text + said.filed, known)) {
        return Redirect{std::format("not run: the text of `{}` is public; {}", command, *bad)};
    }
    return std::nullopt;
}

// Which rules a walk over a line is for. Text that gets published is read as it was written; where
// a worktree goes, with what stands for `$(mktemp -d)` (places_named).
enum class Rules : std::uint8_t { all, as_written, places };

// What is known of the line as a whole, and what reading it took so far.
struct Line {
    Rules rules = Rules::all;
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
        if (whole.rules != Rules::places) {
            if (auto r = check_merge(parsed, at, wheres, start)) {
                return *r;
            }
            if (auto r = check_gh(parsed, at, wheres, known)) {
                return *r;
            }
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
            if (g->sub == "worktree" && whole.rules != Rules::as_written) {
                if (auto r = check_worktree(w, parsed.expands[at], where, known)) {
                    return *r;
                }
            }
            if (whole.rules == Rules::places) {
                continue;
            }
            if (auto r = check_stash(*g, where)) {
                return *r;
            }
            if (g->sub != "push") {
                continue;
            }
            // By its words, so that nothing before it runs for nothing. Where it goes by the
            // configuration, the stop asks git (tools/git_stop.hpp).
            const auto push = as_checked_out(read_push(g->args), g->dir, where.repo_root);
            if (auto why = push_refusal(push); !why.empty()) {
                why += push.by_name()
                           ? " If the configuration sends it to another branch, name that "
                             "one: `git push -f origin main:<branch>`."
                           : "";
                return Redirect{std::move(why)};
            }
        }
    }
    if (whole.rules != Rules::places) {
        if (auto r = check_poll(parsed, start.background)) {
            return *r;
        }
    }
    return Allow{};
}

} // namespace

Verdict inspect_command(std::string_view command, const Where& where) {
    const auto named = places_named(command, false);
    const auto parsed = parse_commands(named);
    const bool as_is = named == command;
    Line whole{.rules = as_is ? Rules::all : Rules::as_written};
    if (command.find_first_of("$`") != std::string_view::npos) {
        whole.known.learn(parsed, where.cwd);
    }
    Line places{.rules = Rules::places, .known = whole.known};
    auto verdict = inspect_one(as_is ? parsed : parse_commands(command), where, whole, 0);
    if (allowed(verdict) && !as_is) {
        verdict = inspect_one(parsed, where, places, 0);
    }
    return !allowed(verdict) || where.user_work == nullptr
               ? verdict
               : keeps_user_work(command, parsed, where, *where.user_work);
}

} // namespace lol::guards
