#include "lol/app/worktree.hpp"

#include "lol/app/lock_dir.hpp"
#include "lol/app/log.hpp"
#include "lol/app/worktree_git.hpp"
#include "lol/config/config.hpp"
#include "lol/config/env.hpp"
#include "lol/config/scrub.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/index_git.hpp"
#include "lol/tools/process.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <expected>
#include <format>
#include <fstream>
#include <optional>
#include <ranges>
#include <sstream>
#include <system_error>

namespace lol::app {

namespace fs = std::filesystem;

using worktrees::append_lines;
using worktrees::git;
using worktrees::git_ok;
using worktrees::main_checkout;
using worktrees::read_file;
using worktrees::read_if_exists;
using worktrees::rev_parse_path;
using worktrees::shell_word;
using worktrees::tail;
using worktrees::trim;

namespace {

constexpr std::size_t kMaxName = 64;

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// `git check-ignore` for one path relative to `dir`.
std::expected<bool, Error>
is_ignored(const RunCommand& run, const fs::path& dir, const std::string& name) {
    auto r = git(run, dir, {"check-ignore", "-q", "--", name});
    if (!r) {
        return std::unexpected(r.error());
    }
    return r->exit == 0;
}

} // namespace

std::expected<bool, Error> exclude_lol_state(const fs::path& root, const RunCommand& run) {
    // A main checkout's .git is its common dir: git has to say only for a linked worktree or a
    // submodule, where .git is a file, and when the environment points git elsewhere. This runs on
    // every start, before the first request.
    // NOLINTBEGIN(concurrency-mt-unsafe): lol never calls setenv
    const bool overridden =
        std::getenv("GIT_DIR") != nullptr || std::getenv("GIT_COMMON_DIR") != nullptr;
    // NOLINTEND(concurrency-mt-unsafe)
    std::optional<fs::path> git_dir;
    std::error_code ec;
    if (!overridden && fs::is_regular_file(root / ".git" / "HEAD", ec)) {
        git_dir = root / ".git";
    } else {
        auto common = rev_parse_path(run, root, "--git-common-dir");
        if (!common) {
            return std::unexpected(common.error());
        }
        git_dir = std::move(*common);
    }
    if (!git_dir) {
        return false; // not a git repository: nothing to hide, nothing written
    }
    const fs::path exclude = *git_dir / "info" / "exclude";
    auto text = read_if_exists(exclude);
    if (!text) {
        return std::unexpected(text.error());
    }
    const std::string existing = std::move(*text);
    // Does a line of the exclude file already hide the dir `entry` (`a/`, or `/a`, or `a`)?
    const auto covered = [&existing](std::string_view entry) {
        const auto bare = entry.substr(0, entry.size() - 1); // without the trailing slash
        std::istringstream lines(existing);
        for (std::string line; std::getline(lines, line);) {
            auto t = trim(line);
            if (t.starts_with('/')) {
                t.remove_prefix(1);
            }
            if (t == entry || t == bare) {
                return true;
            }
        }
        return false;
    };
    std::vector<std::string_view> missing;
    for (const std::string_view entry : kLolState) {
        if (!covered(entry)) {
            missing.push_back(entry);
        }
    }
    // lol's own state dir, when the repo holds it ($HOME as a dotfiles repo): its db, locks and
    // logs must never be staged.
    std::string state_line;
    if (auto home = config::lol_home(config::process_env()); home) {
        const auto rel =
            home->lexically_normal().lexically_relative(root.lexically_normal()).generic_string();
        if (!rel.empty() && rel != "." && !rel.starts_with("..")) {
            // Literal, not a pattern: `profile[1]` would otherwise hide `profile1` instead.
            for (const char c : rel) {
                if (c == '\\' || c == '*' || c == '?' || c == '[') {
                    state_line.push_back('\\');
                }
                state_line.push_back(c);
            }
            if (!state_line.ends_with('/')) {
                state_line.push_back('/');
            }
            if (!covered(state_line)) {
                state_line.insert(0, "/");
                missing.push_back(state_line);
            }
        }
    }
    if (missing.empty()) {
        return false;
    }
    if (auto ok = append_lines(exclude, existing, missing); !ok) {
        return std::unexpected(ok.error());
    }
    return true;
}

std::optional<std::string> let_git_in(const fs::path& root, const RunCommand& run, uid_t me) {
    const auto of_another = [me](const fs::path& path) {
        struct stat st{};
        return ::stat(path.c_str(), &st) == 0 && st.st_uid != me;
    };
    if (!of_another(root) && !of_another(root / ".git")) {
        return std::nullopt;
    }
    const auto asked = git(run, root, {"rev-parse", "--git-dir"});
    if (!asked) { // the probe of the first request says it of the same git
        log::warn("git in {}: {}", root.string(), asked.error().message);
        return std::nullopt;
    }
    return tools::gitq::safe_directory_command(asked->err.shown());
}

namespace {

// Makes `name` ignored in the worktree `tree` before a secret is copied there: a `.env`
// ignored only by the main checkout's uncommitted .gitignore would otherwise show up untracked
// and be staged by the next `git add -A`. Adds `/<name>` to the shared info/exclude when
// needed. False when the worktree still does not ignore it (its own .gitignore un-ignores the
// file on purpose): the caller then does not copy.
std::expected<bool, Error>
ignore_in_tree(const fs::path& tree, const std::string& name, const RunCommand& run) {
    auto ignored = is_ignored(run, tree, name);
    if (!ignored || *ignored) {
        return ignored;
    }
    auto common = rev_parse_path(run, tree, "--git-common-dir");
    if (!common) {
        return std::unexpected(common.error());
    }
    const std::optional<fs::path> git_dir = std::move(*common);
    if (!git_dir) {
        return false;
    }
    const fs::path exclude = *git_dir / "info" / "exclude";
    auto existing = read_if_exists(exclude);
    if (!existing) {
        return std::unexpected(existing.error());
    }
    const std::string line = "/" + name;
    std::istringstream lines(*existing);
    bool present = false;
    for (std::string l; std::getline(lines, l);) {
        present = present || trim(l) == line;
    }
    if (present) {
        return false; // already excluded and still not ignored: the worktree un-ignores it
    }
    if (auto ok = append_lines(exclude, *existing, {line}); !ok) {
        return std::unexpected(ok.error());
    }
    return is_ignored(run, tree, name);
}

// Copies the main checkout's gitignored top-level `.env*` files the worktree lacks, each only
// once the worktree ignores it too.
std::expected<std::vector<fs::path>, Error>
copy_env_files(const fs::path& root, const fs::path& tree, const RunCommand& run) {
    std::vector<fs::path> copied;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(root, ec)) {
        const auto name = entry.path().filename().string();
        // Asked with error codes: a link to itself is no file, and no reason to throw. In the
        // worktree a link counts, whatever it leads to: a copy would go through it.
        std::error_code none;
        if (!name.starts_with(".env") || !entry.is_regular_file(none) ||
            fs::exists(fs::symlink_status(tree / name, none))) {
            continue;
        }
        auto ignored = is_ignored(run, root, name);
        if (!ignored) {
            return std::unexpected(ignored.error());
        }
        if (!*ignored) {
            continue; // tracked or not ignored: git already put it there, or it is not a secret
        }
        auto hidden = ignore_in_tree(tree, name, run);
        if (!hidden) {
            return std::unexpected(hidden.error());
        }
        if (!*hidden) {
            continue; // the worktree un-ignores it: a copy there would be staged
        }
        if (!fs::copy_file(entry.path(), tree / name, fs::copy_options::skip_existing, ec) && ec) {
            fs::remove(tree / name, none); // half a file would pass for the worktree's own
            return std::unexpected(Error{
                .exit = Exit::stopped,
                .message =
                    std::format("cannot copy {} into {}: {}", name, tree.string(), ec.message()),
                .fix = {}});
        }
        copied.push_back(tree / name);
    }
    if (ec) {
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("cannot list {}: {}", root.string(), ec.message()),
                  .fix = {}});
    }
    return copied;
}

// The opening or closing line of a block of code. nullopt for any other line, also for code within
// one that has three marks: "```npm ci```".
struct Fence {
    std::string_view marks; // ``` or ~~~, or more of them
    std::string_view tag;   // the language, and what else stands there
};

std::optional<Fence> fence(std::string_view line) {
    const auto marks = line.substr(0, line.find_first_not_of(line.substr(0, 1)));
    const auto tag = trim(line.substr(marks.size()));
    if (marks.size() < 3 || (marks.front() != '`' && marks.front() != '~') ||
        (marks.front() == '`' && tag.contains('`'))) {
        return std::nullopt;
    }
    return Fence{.marks = marks, .tag = tag};
}

// Who runs the lines of a block with this tag. Empty: nobody, as they are no commands (`json`) or
// not commands alone (`console` has prompts and output).
std::string_view shell_of(std::string_view tag) {
    const auto name = lower(tag.substr(0, tag.find(' ')));
    if (name == "bash") {
        return "bash";
    }
    if (name == "zsh") {
        return "zsh";
    }
    return name.empty() || name == "sh" || name == "shell" ? "sh" : "";
}

// `line` up to its comment, with an `x` for all that a shell takes as it stands: what is in quotes,
// they themselves, and what is behind a backslash. nullopt: it goes on in the next line.
std::optional<std::string> without_quoted(std::string_view line) {
    std::string out{line};
    char quote = '\0';
    for (std::size_t i = 0; i < out.size(); ++i) {
        const char c = out[i];
        const bool escapes = c == '\\' && quote != '\'';
        if (escapes && i + 1 == out.size()) {
            return std::nullopt;
        }
        if (quote == '\0' && !escapes && c != '"' && c != '\'') {
            if (line.substr(i).starts_with(" #")) {
                out.resize(i);
            }
            continue;
        }
        out[i] = 'x';
        if (escapes) {
            out[++i] = 'x';
        } else if (quote == '\0') {
            quote = c;
        } else if (c == quote) {
            quote = '\0';
        }
    }
    return quote == '\0' ? std::optional{std::move(out)} : std::nullopt;
}

// Whether `command`, which has no comment any more, looks like a line for a shell. What does not,
// fails there, and then `lol -w` does not open: what a block without a tag may hold as well (a
// config file's `{`, `port: 80` and `port = 80`, a prompt's `$ ` and `me@host:~% `), how a program
// is used (`<dir>`, `[--all]`), a file's name (`docs/setup.md`, `scripts/`), an agent's own command
// (`/setup`), and one that goes on in the next line.
bool is_command(std::string_view command) {
    const auto bare = without_quoted(command);
    if (!bare) {
        return false;
    }
    if (bare->starts_with("[ ") || bare->starts_with("[[ ")) { // a test, and what depends on it
        return bare->contains("] && ") || bare->contains("] || ");
    }
    const auto length = std::min(bare->find_first_of(" \t"), bare->size());
    const auto rest = trim(std::string_view{*bare}.substr(length));
    std::string first{command.substr(0, length)};
    const auto quotes = std::erase_if(first, [](char c) { return c == '"' || c == '\''; });
    if (first.empty() || first == "$" ||
        (quotes > 0 && !first.contains('/') && !first.contains('=')) ||
        (std::isalpha(static_cast<unsigned char>(first.front())) == 0 &&
         !std::string_view{"./~_$("}.contains(first.front())) ||
        std::string_view{":,$%>#"}.contains(first.back()) || rest.starts_with('=')) {
        return false;
    }
    // Not a redirect (`<(`, `< seed.sql`), nor a test (`[ -f x ]`).
    const auto angle = bare->substr(std::min(bare->find('<'), bare->size()));
    if (angle.size() > 1 && std::isalpha(static_cast<unsigned char>(angle[1])) != 0 &&
        angle.contains('>')) {
        return false;
    }
    for (auto at = bare->find(" ["); at != std::string::npos; at = bare->find(" [", at + 1)) {
        const auto square = std::string_view{*bare}.substr(at);
        if (!square.starts_with(" [ ") && !square.starts_with(" [[ ")) {
            return false;
        }
    }
    if (first.starts_with('/') && first.rfind('/') == 0) {
        return false;
    }
    if (!rest.empty()) {
        return true;
    }
    const fs::path file{first};
    const auto ending = file.extension();
    return !first.contains('=') && file.has_filename() &&
           !file.filename().native().starts_with('.') &&
           (ending.empty() || ending == ".sh" || ending == ".bash" || first.starts_with("./"));
}

// Where only a word beside it says that `command` is the setup: one with a variable, or that clones
// the project, is an example for a person.
bool can_run(std::string_view command) {
    return is_command(command) && !command.contains('$') && !command.starts_with("git clone");
}

// The command of a list line such as "- **Setup**: `npm ci` (once)"; empty when it is none. With a
// second pair of backticks it is a sentence. "Install" alone is mostly the program itself, and
// "Setup files" are no command.
std::string_view listed_setup(std::string_view line) {
    const auto colon = line.find(':');
    const auto open = line.find('`');
    const auto close = open == std::string_view::npos ? open : line.find('`', open + 1);
    if (!(line.starts_with("- ") || line.starts_with("* ")) || close == std::string_view::npos ||
        colon > open || line.find('`', close + 1) != std::string_view::npos ||
        line.substr(colon + 1, open - colon - 1).find_first_not_of(" *_") !=
            std::string_view::npos) {
        return {};
    }
    auto label = line.substr(2, colon - 2);
    label.remove_prefix(std::min(label.find_first_not_of(" *_"), label.size()));
    label = label.substr(0, label.find_last_not_of(" *_") + 1);
    const auto said = lower(label);
    const bool names_it = said == "setup" || said == "setup command" || said == "setup script" ||
                          said == "bootstrap" || said.starts_with("install dep");
    const auto command = trim(line.substr(open + 1, close - open - 1));
    return names_it && can_run(command) ? command : std::string_view{};
}

SetupCommand found_setup(std::string_view line, std::string_view shell) {
    // `[[` is none of sh's, whatever the block says.
    const bool needs_bash = shell == "sh" && without_quoted(line).value_or("").contains("[[ ");
    return {.line = std::string{line}, .shell = std::string{needs_bash ? "bash" : shell}};
}

bool is_setup_line(std::string_view command, std::string_view comment) {
    const auto cmd = lower(command);
    const auto first = cmd.substr(0, cmd.find(' '));
    const auto base = fs::path{first}.filename().string();
    if (base == "setup" || base == "setup.sh" || base == "bootstrap" || base == "bootstrap.sh") {
        return true;
    }
    for (const auto* prefix : {"make setup",
                               "just setup",
                               "npm run setup",
                               "pnpm setup",
                               "bun run setup",
                               "yarn setup",
                               "mise run setup"}) {
        if (cmd == prefix || cmd.starts_with(std::string{prefix} + " ")) {
            return true;
        }
    }
    // The comment says so when it begins with it (`# install deps`, `# setup: toolchain`); a
    // word further in (`# wipes the db; run setup first`) is no claim about this line.
    const auto note = lower(trim(comment));
    return std::ranges::any_of(std::array<std::string_view, 3>{"setup", "install", "bootstrap"},
                               [&](std::string_view word) { return note.starts_with(word); });
}

} // namespace

std::expected<void, Error> check_worktree_name(std::string_view name) {
    static const config::Scrubber shapes{{}};
    return check_worktree_name(name, shapes);
}

std::expected<void, Error> check_worktree_name(std::string_view name,
                                               const config::Scrubber& keys) {
    if (!keys.find(name).spans.empty()) {
        return std::unexpected(
            Error{.exit = Exit::config,
                  .message = "the worktree name holds a key: it would be published as the name of "
                             "its branch",
                  .fix = "lol -w my-branch"});
    }
    const bool ok =
        !name.empty() && name.size() <= kMaxName && name.front() != '.' && name.front() != '-' &&
        std::ranges::all_of(name,
                            [](char c) {
                                return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
                                       c == '.' || c == '_' || c == '-';
                            }) &&
        !name.contains("..") && !name.ends_with(".lock") && !name.ends_with('.') && name != "trash";
    if (!ok) {
        return std::unexpected(Error{
            .exit = Exit::config,
            .message =
                std::format("bad worktree name \"{}\": use letters, digits, '.', '_', '-'", name),
            .fix = "lol -w my-branch"});
    }
    return {};
}

std::optional<SetupCommand> setup_command(std::string_view rules) {
    std::string heading;
    bool had_block = false; // of commands, under this heading
    std::string open;       // the marks that opened the block this line is in
    std::string shell;      // who runs its lines
    std::size_t commands = 0;
    std::string last; // of them, when can_run()
    std::istringstream lines{std::string{rules}};
    for (std::string raw; std::getline(lines, raw);) {
        const auto line = trim(raw);
        const auto marks = fence(line);
        if (marks && open.empty()) {
            open = marks->marks;
            shell = shell_of(marks->tag);
            commands = 0;
            continue;
        }
        if (marks && marks->tag.empty() && marks->marks.starts_with(open)) {
            // A later block holds what the first one's commands print, or another step.
            if (heading == "setup" && !had_block && commands == 1 && !last.empty()) {
                return found_setup(last, shell);
            }
            had_block = had_block || !shell.empty();
            open.clear();
            continue;
        }
        if (open.empty()) {
            if (line.starts_with('#')) {
                heading =
                    lower(trim(line.substr(std::min(line.find_first_not_of('#'), line.size()))));
                had_block = false;
            } else if (const auto command = listed_setup(line); !command.empty()) {
                return found_setup(command, "sh");
            }
            continue;
        }
        if (shell.empty() || line.empty() || line.starts_with('#') ||
            (!heading.contains("command") && !heading.contains("setup") &&
             !heading.contains("install"))) {
            continue;
        }
        const auto bare = without_quoted(line);
        const auto end = bare ? bare->size() : line.size();
        const auto command = trim(line.substr(0, end));
        const auto comment = line.substr(std::min(end + 2, line.size()));
        if (is_command(command) && is_setup_line(command, comment)) {
            // As written: the shell reads its quotes and its comment itself.
            return found_setup(line, shell);
        }
        ++commands;
        last = can_run(command) ? line : std::string_view{};
    }
    return std::nullopt;
}

namespace {

// In the worktree's own git dir (.git/worktrees/<name>/): git never shows them in a status.
constexpr std::string_view kSetupDone = "lol-setup-done";
constexpr std::string_view kSubmodulesDone = "lol-submodules-done";

// An existing `.claude/worktrees/<name>` is reused only when it is a worktree of this repo
// (same common git dir), checked out at its top level, on lol/<name>.
std::expected<void, Error>
check_reusable(const fs::path& repo_root, const Worktree& wt, const RunCommand& run) {
    const auto name = wt.path.filename().string();
    const auto not_ours = [&](std::string why) {
        return std::unexpected(Error{.exit = Exit::config,
                                     .message = std::format("{} {}", wt.path.string(), why),
                                     .fix = std::format("remove it, then: lol -w {}", name)});
    };
    auto top = rev_parse_path(run, wt.path, "--show-toplevel");
    if (!top) {
        return std::unexpected(top.error());
    }
    const std::optional<fs::path> top_dir = std::move(*top);
    std::error_code ec;
    if (!top_dir || !fs::equivalent(*top_dir, wt.path, ec)) {
        return not_ours("exists but is not a git worktree");
    }
    auto mine = rev_parse_path(run, repo_root, "--git-common-dir");
    auto theirs = rev_parse_path(run, wt.path, "--git-common-dir");
    if (!mine || !theirs) {
        return std::unexpected(!mine ? mine.error() : theirs.error());
    }
    const std::optional<fs::path> my_git = std::move(*mine);
    const std::optional<fs::path> their_git = std::move(*theirs);
    if (!my_git || !their_git || !fs::equivalent(*my_git, *their_git, ec)) {
        return not_ours("is a checkout of another repository, not a worktree of this one");
    }
    auto branch = git_ok(run, wt.path, {"branch", "--show-current"});
    if (!branch) {
        return std::unexpected(branch.error());
    }
    const auto current = trim(*branch);
    if (current != wt.branch) {
        return std::unexpected(Error{
            .exit = Exit::config,
            .message = std::format("{} is on {}, not {}",
                                   wt.path.string(),
                                   current.empty() ? std::string_view{"a detached HEAD"} : current,
                                   wt.branch),
            .fix = std::format("git -C {} switch {}", shell_word(wt.path.string()), wt.branch)});
    }
    return {};
}

// What the checkout at `tree`, whose git dir is `git_dir`, holds and `commit` does not, of one that
// git was killed in the middle of checking out: a path, nullopt = nothing. Git compares, with an
// index of its own, as the checkout has none yet.
std::expected<std::optional<std::string>, Error> only_in_half_made(const fs::path& tree,
                                                                   const fs::path& git_dir,
                                                                   const std::string& commit,
                                                                   const RunCommand& run) {
    struct Index {
        fs::path path;

        explicit Index(fs::path p) : path(std::move(p)) {}

        Index(const Index&) = delete;
        Index& operator=(const Index&) = delete;
        Index(Index&&) = delete;
        Index& operator=(Index&&) = delete;

        ~Index() {
            std::error_code ec;
            fs::remove(path, ec);
        }
    };

    const Index index{git_dir / "lol-look"};
    const auto look =
        [&](const std::vector<std::string>& args) -> std::expected<std::string, Error> {
        std::vector<std::string> argv{
            "env", "GIT_INDEX_FILE=" + index.path.string(), "git", "-C", tree.string()};
        argv.insert(argv.end(), args.begin(), args.end());
        auto r = run(argv, tree);
        if (!r || r->exit != 0 || r->truncated) {
            return std::unexpected(
                Error{.exit = Exit::stopped,
                      .message = std::format("git cannot say what is in {}, whose checkout was cut "
                                             "short: {}",
                                             tree.string(),
                                             r ? trim(tail(r->err.shown())) : r.error()),
                      .fix = {}});
        }
        return std::move(r->out);
    };
    if (auto read = look({"read-tree", commit}); !read) {
        return std::unexpected(read.error());
    }
    const auto status = look({"status",
                              "--porcelain",
                              "-z",
                              "--ignored",
                              "--untracked-files=all",
                              "--no-renames",
                              "--ignore-submodules=all"});
    if (!status) {
        return std::unexpected(status.error());
    }
    for (const auto part : std::views::split(std::string_view{*status}, '\0')) {
        const std::string_view record{part}; // `XY <path>`: X is `commit` against HEAD
        if (record.size() < 4 || record[1] == 'D' || record[1] == ' ') {
            continue; // not written yet, or as committed
        }
        const auto path = record.substr(3);
        std::error_code ec;
        if (record[1] == 'M' && fs::file_size(tree / path, ec) == 0 && !ec) {
            continue; // made, and nothing in it yet
        }
        return std::optional{std::string{path}};
    }
    return std::optional<std::string>{};
}

// A checkout without an index that is no half made one: git had finished it, and work was done
// there.
Error index_lost(const fs::path& tree, std::string_view so) {
    return Error{
        .exit = Exit::config,
        .message = std::format(
            "{} has lost its index, and {}: lol takes nothing of it away", tree.string(), so),
        .fix = std::format("git -C {} reset", shell_word(tree.string()))};
}

// Asked before lol takes the checkout `tree` away, and `git_dir` with it: refuses while there is a
// repository in either, as what is in that may be nowhere else. Git makes a checkout's submodules
// once its index is written, so none is in a half made one.
std::expected<void, Error> refuse_with_repositories(const fs::path& tree, const fs::path& git_dir) {
    if (fs::exists(git_dir / "modules")) {
        return std::unexpected(index_lost(tree, "it has submodules"));
    }
    std::error_code ec;
    fs::recursive_directory_iterator it(tree, ec);
    for (; !ec && it != fs::recursive_directory_iterator{}; it.increment(ec)) {
        if (it->path().filename() != ".git") {
            continue;
        }
        if (it.depth() > 0) {
            return std::unexpected(index_lost(
                tree, std::format("{} in it is a repository", it->path().parent_path().string())));
        }
        it.disable_recursion_pending(); // its own
    }
    if (ec) {
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("cannot read {}: {}", tree.string(), ec.message()),
                  .fix = {}});
    }
    return {};
}

// Takes the worktree away when git was killed while it checked the files out (a timeout, an exit, a
// power cut). Git writes a worktree's index last: without one, every file of the commit passes for
// deleted, and the next commit there would delete them.
std::expected<void, Error>
drop_half_made(const fs::path& repo_root, const fs::path& tree, const RunCommand& run) {
    const auto found = rev_parse_path(run, tree, "--git-dir");
    if (!found) {
        return std::unexpected(found.error());
    }
    const std::optional<fs::path>& git_dir = *found;
    if (!git_dir || fs::exists(*git_dir / "index")) {
        return {};
    }
    if (auto ok = refuse_with_repositories(tree, *git_dir); !ok) {
        return ok;
    }
    // Its reflog goes with it. The HEAD of one that git was killed in has seen one commit only.
    const auto been = git_ok(run, tree, {"rev-list", "-g", "HEAD", "--"});
    if (!been) {
        return std::unexpected(been.error());
    }
    const auto now = been->substr(0, been->find('\n'));
    for (const auto part : std::views::split(std::string_view{*been}, '\n')) {
        if (const std::string_view commit{part}; !commit.empty() && commit != now) {
            return std::unexpected(
                index_lost(tree, std::format("its HEAD was on {} once", commit.substr(0, 12))));
        }
    }
    auto only = only_in_half_made(tree, *git_dir, "HEAD", run);
    if (!only) {
        return std::unexpected(only.error());
    }
    if (const std::optional<std::string>& path = *only; path.has_value()) {
        return std::unexpected(
            Error{.exit = Exit::config,
                  .message = std::format("{} was never finished: git was stopped while it checked "
                                         "the files out, and {} in it is not as committed",
                                         tree.string(),
                                         *path),
                  .fix = std::format("keep what you need of it, then: git -C {} worktree remove "
                                     "--force --force {}",
                                     shell_word(repo_root.string()),
                                     shell_word(tree.string()))});
    }
    log::info("worktrees: {} was never finished: made anew", tree.string());
    // Twice: git still has its own lock on it.
    auto removed =
        git_ok(run, repo_root, {"worktree", "remove", "--force", "--force", tree.string()});
    if (!removed) {
        return std::unexpected(removed.error());
    }
    return {};
}

// Is `branch` merged work: commits of its own, all landed on the remote's base? Joining it would
// bring a landed PR back to life; it moves aside, and the name starts fresh.
bool merged_branch(const fs::path& root, const std::string& branch, const RunCommand& run) {
    const auto base = worktrees::base_ref(root, {}, run);
    if (!base) {
        return false; // nothing to tell merged by: joined, as before
    }
    const auto merged = worktrees::landed(run, root, "refs/heads/" + branch, *base);
    return merged && *merged && worktrees::work_begun(root, branch, run) == worktrees::Begun::yes;
}

// A worktree that exists, before its submodules and its setup: what is still to be done, as no mark
// in its git dir says it was.
struct Prepared {
    Worktree wt;
    fs::path git_dir;
    std::optional<SetupCommand> setup;
    bool submodules = false; // checked out before the setup
    // The lock of its git dir, held until it is ready to work in: whoever made it has it from the
    // start, whoever opens it meanwhile waits (`shared` = there is something to wait for).
    tools::UniqueFd making{};
    bool shared = false;
};

struct Submodule {
    std::string path;
    std::string commit; // the one its superproject has
};

std::expected<std::vector<Submodule>, Error> submodules_of(const fs::path& tree,
                                                           const RunCommand& run) {
    // No answer and half of one are not "none": that would be marked as done, for good.
    const auto no_answer = [&tree](const std::expected<CommandResult, Error>& r) {
        return std::unexpected(
            r ? Error{.exit = Exit::stopped,
                      .message = std::format("git cannot say which submodules {} has: {}",
                                             tree.string(),
                                             r->truncated ? "more than lol reads"
                                                          : trim(tail(r->err.shown()))),
                      .fix = {}}
              : r.error());
    };
    std::vector<Submodule> out;
    if (!fs::exists(tree / ".gitmodules")) {
        return out;
    }
    const auto named =
        git(run,
            tree,
            {"config", "-z", "-f", ".gitmodules", "--get-regexp", R"(^submodule\..*\.path$)"});
    // It names none; git says the same of one that it may not read.
    if (named && named->exit == 1 && std::ifstream{tree / ".gitmodules"}) {
        return out;
    }
    if (!named || named->truncated || named->exit != 0) {
        return no_answer(named);
    }
    std::vector<std::string> args{"--literal-pathspecs", "ls-files", "-s", "-z", "--"};
    for (const auto part : std::views::split(std::string_view{named->out}, '\0')) {
        const std::string_view entry{part}; // `<key>\n<path>`
        if (const auto at = entry.find('\n'); at != std::string_view::npos) {
            args.emplace_back(entry.substr(at + 1));
        }
    }
    const auto listed = git(run, tree, args);
    if (!listed || listed->truncated || listed->exit != 0) {
        return no_answer(listed);
    }
    for (const auto part : std::views::split(std::string_view{listed->out}, '\0')) {
        const std::string_view entry{part}; // `160000 <commit> 0\t<path>`
        if (const auto tab = entry.find('\t');
            entry.starts_with("160000 ") && tab != std::string_view::npos) {
            const auto commit = entry.substr(7);
            out.push_back({.path = std::string{entry.substr(tab + 1)},
                           .commit = std::string{commit.substr(0, commit.find(' '))}});
        }
    }
    return out;
}

std::string update_submodules(const fs::path& tree) {
    return std::format("git -C {} submodule update --init --recursive", shell_word(tree.string()));
}

// A worktree, and where git keeps the git dirs of its submodules.
struct Checkout {
    fs::path tree;
    fs::path modules;
};

// Moves what a killed git left out of the way of the next one, into the worktree's own git dir;
// what is not there needs none of it. It is not deleted: a hook or a setting of somebody's in it
// looks like what git wrote.
std::error_code set_aside(const fs::path& what, const Checkout& in) {
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(what, ec))) {
        return ec == std::errc::no_such_file_or_directory ? std::error_code{} : ec;
    }
    const auto dir = in.modules.parent_path() / "lol-set-aside";
    fs::create_directories(dir, ec);
    if (ec) {
        return ec;
    }
    int n = 1;
    const auto to = [&] { return dir / std::format("{}.{}", what.filename().string(), n); };
    while (fs::symlink_status(to(), ec).type() != fs::file_type::not_found) {
        if (ec) {
            return ec;
        }
        ++n;
    }
    fs::rename(what, to(), ec);
    if (!ec) {
        log::info(
            "worktrees: {} was left by a git that is gone: now {}", what.string(), to().string());
    }
    return ec;
}

// Is there a repository in the git dir `git_dir`, or may there be? Git keeps the git dir of a
// submodule called `lib/foo` in the one of `lib` when that is no repository yet: commits that are
// nowhere else. `lib/refs/x` is as good a name, so it is looked for everywhere in there.
bool repository_below(const fs::path& git_dir) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(git_dir, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (it.depth() > 0 && it->path().filename() == "objects") {
            return true;
        }
    }
    return static_cast<bool>(ec);
}

// Takes a submodule away that git was killed in, as drop_half_made() does a worktree: `git
// submodule update` would pass over it, every file of its commit staged as deleted. Its git dir
// is set aside, and only when it was still being cloned and has no object yet: a commit that is
// nowhere else may be in any other, on a ref, in a reflog or on neither, and git checks the
// submodule out from it again.
std::expected<void, Error> drop_half_made_submodule(const fs::path& at,
                                                    const fs::path& git_dir,
                                                    const std::string& commit,
                                                    const Checkout& in,
                                                    const RunCommand& run) {
    const auto objects = git_ok(run, at, {"count-objects", "-v"});
    // What HEAD alone has: checked out anew, nothing would show it any more.
    const auto adrift = git_ok(run,
                               at,
                               {"rev-list",
                                "--ignore-missing",
                                "--max-count=1",
                                "--all",
                                "--not",
                                "--branches",
                                "--tags",
                                "--remotes",
                                commit});
    if (!objects || !adrift) {
        return std::unexpected(!objects ? objects.error() : adrift.error());
    }
    if (!adrift->empty()) {
        return std::unexpected(
            index_lost(at, std::format("its commit {} is on no branch", adrift->substr(0, 12))));
    }
    const bool empty = objects->starts_with("count: 0\n") && objects->contains("\nin-pack: 0\n");
    const auto rest = empty ? git_dir : git_dir / "index.lock"; // the killed git's own
    if (auto ok = refuse_with_repositories(at, rest); !ok) {
        return ok;
    }
    if (empty && repository_below(git_dir)) {
        return std::unexpected(Error{
            .exit = Exit::config,
            .message = std::format("the submodule {} was never finished, and the git directory of "
                                   "another one is in its own, {}: lol takes neither away",
                                   at.string(),
                                   git_dir.string()),
            .fix = std::format("keep what you need of it, give it another name in .gitmodules, "
                               "then: rm -rf {}",
                               shell_word(at.string()))});
    }
    std::error_code ec;
    const auto from = fs::relative(git_dir, at, ec);
    if (from.empty() || *from.begin() != "..") { // `git clone X at`, not git's own doing
        return std::unexpected(index_lost(at, "its git directory is in it"));
    }
    const auto known = git(run, at, {"cat-file", "-e", commit + "^{commit}"});
    if (!known) {
        return std::unexpected(known.error());
    }
    std::optional<std::string> only;
    if (known->exit == 0) {
        auto found = only_in_half_made(at, git_dir, commit, run);
        if (!found) {
            return std::unexpected(found.error());
        }
        only = std::move(*found);
    } else { // killed as it was cloned: git has written none of its files yet
        for (fs::directory_iterator it(at, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->path().filename() != ".git") {
                only = it->path().filename().string();
            }
        }
        if (ec) {
            return std::unexpected(
                Error{.exit = Exit::stopped,
                      .message = std::format("cannot read {}: {}", at.string(), ec.message()),
                      .fix = {}});
        }
    }
    if (only) {
        return std::unexpected(Error{
            .exit = Exit::config,
            .message = std::format("the submodule {} was never finished: git was stopped while it "
                                   "checked the files out, and {} in it is not as committed",
                                   at.string(),
                                   *only),
            .fix = std::format("keep what you need of it, then: rm -rf {} {}",
                               shell_word(at.string()),
                               shell_word(rest.string()))});
    }
    fs::remove_all(at, ec);
    if (!ec) {
        ec = set_aside(rest, in);
    }
    if (ec) {
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("cannot take away {}, a submodule git never finished: {}",
                                         at.string(),
                                         ec.message()),
                  .fix = {}});
    }
    log::info("worktrees: the submodule {} was never finished: made anew", at.string());
    return {};
}

// Why a git may still be at work on `file`, in the modules of `in`; "" = none can. Git writes such
// a file, a few lines, in one go: so none is when this user's git wrote it a while ago and nobody
// is in the worktree. Another lol is not, either: the caller has the worktree's lock.
std::string in_work(const fs::path& file, const Checkout& in) {
    constexpr std::chrono::seconds kLongest{10};
    struct stat st{};
    if (::lstat(file.c_str(), &st) != 0) {
        return errno == ENOENT ? "" : std::generic_category().message(errno); // done with it
    }
    if (!S_ISREG(st.st_mode) || st.st_uid != ::geteuid()) {
        return "it is not a file of yours";
    }
    if (std::chrono::system_clock::from_time_t(st.st_mtim.tv_sec) + kLongest >
        std::chrono::system_clock::now()) {
        return "it was written just now";
    }
    return worktrees::process_inside(in.tree) || worktrees::process_inside(in.modules)
               ? "a process is running in the worktree"
               : "";
}

// A git that was killed as it wrote the config of a submodule left its lock on it, and every git
// after it stops there. Takes such locks away when no git is at work on them; else says why the
// first one stays, "" = none does.
std::string drop_stale_locks(const Checkout& in) {
    std::error_code ec;
    std::vector<fs::path> locks;
    for (fs::recursive_directory_iterator it(in.modules, ec), end; !ec && it != end;
         it.increment(ec)) {
        const auto name = it->path().filename();
        if (name == "objects") {
            it.disable_recursion_pending();
        } else if (name == "config.lock") {
            locks.push_back(it->path());
        }
    }
    for (const auto& lock : locks) {
        auto why = in_work(lock, in);
        if (why.empty()) {
            ec = set_aside(lock, in);
            why = ec ? ec.message() : "";
        }
        if (!why.empty()) {
            return std::format("lol leaves {} as it is: {}", lock.string(), why);
        }
    }
    return {};
}

// Adds to `line` the shell commands that get the submodules missing in `tree` and below, each run
// in the checkout it is missing from, `in` itself or one in it. One that is there is never named,
// whatever it lacks: an update would take the commit away that somebody has checked out in it. One
// that git was killed in is taken away on the way.
std::expected<void, Error> missing_submodules(const fs::path& tree,
                                              const Checkout& in,
                                              const RunCommand& run,
                                              std::string& line) {
    const auto submodules = submodules_of(tree, run);
    if (!submodules) {
        return std::unexpected(submodules.error());
    }
    std::string missing;
    for (const auto& sub : *submodules) {
        const auto at = tree / sub.path;
        if (!fs::exists(at / ".git")) {
            missing += ' ' + shell_word(sub.path);
            continue;
        }
        const auto found = rev_parse_path(run, at, "--git-dir");
        if (!found) {
            return std::unexpected(found.error());
        }
        const std::optional<fs::path>& git_dir = *found;
        if (!git_dir) {
            return std::unexpected(
                Error{.exit = Exit::config,
                      .message = std::format("git cannot read the submodule {}", at.string()),
                      .fix = std::format("git -C {} status says why", shell_word(at.string()))});
        }
        if (!fs::exists(*git_dir / "index")) { // git writes it last
            if (auto ok = drop_half_made_submodule(at, *git_dir, sub.commit, in, run); !ok) {
                return ok;
            }
            missing += ' ' + shell_word(sub.path);
            continue;
        }
        if (auto ok = missing_submodules(at, in, run, line); !ok) {
            return ok;
        }
    }
    if (!missing.empty()) {
        line += line.empty() ? "" : " && ";
        line += update_submodules(tree) + " --" + missing;
    }
    return {};
}

// `git worktree add` leaves a submodule's directory empty: reads, greps and builds there would
// miss its code with no hint. This checks them out like a clone would, in the setup's time budget;
// empty = nothing to do. A worktree lol has just made gets them all, one whose submodules never all
// came (lol was killed at it, the network was down, an older lol made it) those it lacks. Once they
// were all there (kSubmodulesDone) lol never touches them again: what a revision the user switched
// to needs is theirs.
std::expected<std::string, Error>
submodules_due(const Worktree& wt, const Checkout& in, const RunCommand& run) {
    if (wt.created) {
        return update_submodules(wt.path);
    }
    std::string line;
    if (auto ok = missing_submodules(wt.path, in, run, line); !ok) {
        return std::unexpected(ok.error());
    }
    return line;
}

// What a command that failed said last.
std::string last_words(std::string_view out, std::string_view err, const config::Scrubber* known) {
    const std::string end = tail(config::scrubbed_lines(err.empty() ? out : err, known));
    const auto said = trim(end);
    return said.empty() ? "it said nothing" : std::string{said};
}

// The update failed: the open fails, and the worktree stays as it is (nothing is removed: another
// open may already be at work in it). The next open tries again. `line`: what was run.
Error submodules_failed(const fs::path& tree, const std::string& line, std::string_view why) {
    return Error{.exit = Exit::stopped,
                 .message = std::format("the submodules of {} could not be checked out: {} (to do "
                                        "without one: git config submodule.<name>.update none)",
                                        tree.string(),
                                        why),
                 .fix = line};
}

// `checkout`: see ensure_worktree().
std::expected<Prepared, Error> prepare_worktree(const fs::path& start,
                                                std::string_view name,
                                                const RunCommand& run,
                                                const RunCommand& checkout) {
    if (auto ok = check_worktree_name(name); !ok) {
        return std::unexpected(ok.error());
    }
    const auto repo_root = main_checkout(start, run);
    Worktree wt{.path = repo_root / ".claude" / "worktrees" / std::string{name},
                .branch = std::format("lol/{}", name),
                .created = false,
                .copied_env = {},
                .setup = std::nullopt};
    if (auto ok = exclude_lol_state(repo_root, run); !ok) {
        return std::unexpected(ok.error());
    }
    std::error_code ec;
    fs::create_directories(wt.path.parent_path(), ec);
    if (ec) {
        return std::unexpected(Error{
            .exit = Exit::stopped,
            .message =
                std::format("cannot create {}: {}", wt.path.parent_path().string(), ec.message()),
            .fix = {}});
    }
    auto creating = lock_dir(wt.path.parent_path()); // create-or-reuse and .env*, one at a time
    if (fs::exists(wt.path)) {
        if (auto ok = check_reusable(repo_root, wt, run); !ok) {
            return std::unexpected(ok.error());
        }
        if (auto ok = drop_half_made(repo_root, wt.path, run); !ok) {
            return std::unexpected(ok.error());
        }
    }
    if (!fs::exists(wt.path)) {
        auto listed = worktrees::list_worktrees(repo_root, run);
        if (!listed) {
            return std::unexpected(listed.error());
        }
        std::error_code real_ec;
        const auto real = fs::weakly_canonical(wt.path, real_ec);
        bool in_use = false; // the branch, somewhere else
        for (const auto& other : *listed) {
            // Gone, yet git still has it (a drive not mounted, a checkout removed by hand): its
            // record holds what only git knows (the index, staged edits). lol never drops it; the
            // user does.
            if (other.path == real) {
                return std::unexpected(Error{
                    .exit = Exit::config,
                    .message = std::format("{} is gone, but git still has it as a worktree (a "
                                           "drive not mounted? removed by hand?)",
                                           wt.path.string()),
                    .fix = std::format("mount it again, or drop git's record: git -C {} worktree "
                                       "remove {}",
                                       shell_word(repo_root.string()),
                                       shell_word(wt.path.string()))});
            }
            if (other.branch != wt.branch) {
                continue;
            }
            if (other.path.parent_path() == real.parent_path() / worktrees::kTrash) {
                // lol was killed before it renamed the branch.
                worktrees::free_name(repo_root, other.path, other.branch, run);
            } else {
                in_use = true;
            }
        }
        auto branch =
            git(run, repo_root, {"rev-parse", "--verify", "--quiet", "refs/heads/" + wt.branch});
        if (!branch) {
            return std::unexpected(branch.error());
        }
        // One that is checked out elsewhere is not lol's to rename: git refuses it below.
        if (branch->exit == 0 && !in_use && merged_branch(repo_root, wt.branch, run)) {
            // As a pruned one's: lol deletes no branch, and a squash merge left its commits there.
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count();
            worktrees::free_name(
                repo_root, wt.path.parent_path() / std::format("{}-{}", now, name), wt.branch, run);
            branch->exit = 1; // made again from HEAD below
        }
        std::vector<std::string> add{"worktree", "add", "--quiet"};
        if (branch->exit == 0) {
            add.insert(add.end(), {wt.path.string(), wt.branch});
        } else {
            add.insert(add.end(), {"-b", wt.branch, wt.path.string()});
        }
        if (auto added = git_ok(checkout ? checkout : run, repo_root, add); !added) {
            return std::unexpected(std::move(added.error()));
        }
        wt.created = true;
    }
    auto copied = copy_env_files(repo_root, wt.path, run);
    if (!copied) {
        return std::unexpected(copied.error());
    }
    wt.copied_env = std::move(*copied);
    // Setup runs until it has succeeded once: a failed setup leaves the checkout behind, and the
    // next `lol -w` for the name must not reuse it without its deps.
    auto found = rev_parse_path(run, wt.path, "--git-dir");
    if (!found) {
        return std::unexpected(found.error());
    }
    const std::optional<fs::path> git_dir = std::move(*found);
    if (!git_dir) {
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("cannot find the git dir of {}", wt.path.string()),
                  .fix = {}});
    }
    Prepared out{.wt = std::move(wt), .git_dir = *git_dir, .setup = std::nullopt};
    out.submodules =
        fs::exists(out.wt.path / ".gitmodules") && !fs::exists(*git_dir / kSubmodulesDone);
    if (out.wt.created) {
        out.making = lock_dir(*git_dir); // nobody else can have it yet
    }
    out.shared = out.submodules && !out.wt.created;
    creating = {};
    if (fs::exists(*git_dir / kSetupDone)) {
        return out;
    }
    for (const auto* rules : {"CLAUDE.md", "AGENTS.md"}) {
        if (out.setup || !fs::exists(out.wt.path / rules)) {
            continue;
        }
        const auto text = read_file(out.wt.path / rules);
        if (!text) {
            return std::unexpected(text.error());
        }
        out.setup = setup_command(*text);
        if (out.setup && tools::find_program(out.setup->shell).empty()) {
            out.setup->shell = "sh"; // most lines are the same for it
        }
    }
    if (out.setup) {
        out.wt.setup = out.setup->line;
        out.shared = !out.wt.created;
    }
    return out;
}

Error setup_failed(const fs::path& tree, const SetupCommand& setup, std::string_view why) {
    return Error{
        .exit = Exit::stopped,
        .message = std::format("worktree setup `{}` failed: {}", setup.line, why),
        .fix = std::format(
            "cd {} && {} -c {}", shell_word(tree.string()), setup.shell, shell_word(setup.line))};
}

// One thing to run before a worktree is ready to work in.
struct Step {
    std::vector<std::string> argv{}; // empty: nothing to run, only to mark
    std::string_view mark{};         // the file in its git dir that says it is done, for good
    std::string line{};              // and what stands in it
    bool heavy = false;              // the project's setup, an install or a build
    std::string fix{};               // the submodules' own command, for the user when it fails
    std::string left{};              // a lock in its way, and why it is still there
};

// What is still to be done, maybe by whoever this start waited for; without a mark = nothing.
std::expected<Step, Error> next_step(const Prepared& p, const RunCommand& run) {
    if (p.submodules && !fs::exists(p.git_dir / kSubmodulesDone)) {
        const Checkout in{.tree = p.wt.path, .modules = p.git_dir / "modules"};
        auto left = drop_stale_locks(in);
        auto due = submodules_due(p.wt, in, run);
        if (!due && !left.empty()) {
            due.error().message += "; " + left;
        }
        if (!due) {
            return std::unexpected(due.error());
        }
        Step step{.mark = kSubmodulesDone,
                  .line = "done",
                  .fix = std::move(*due),
                  .left = std::move(left)};
        if (p.wt.created) {
            step.argv = {
                "git", "-C", p.wt.path.string(), "submodule", "update", "--init", "--recursive"};
        } else if (!step.fix.empty()) {
            step.argv = {"sh", "-c", step.fix}; // a git for each checkout that lacks some
        }
        return step;
    }
    if (p.setup && !fs::exists(p.git_dir / kSetupDone)) {
        return Step{.argv = {p.setup->shell, "-c", p.setup->line},
                    .mark = kSetupDone,
                    .line = p.setup->line,
                    .heavy = true};
    }
    return Step{};
}

// `failed`: why it did, empty = it did not, and is marked.
std::expected<void, Error> end_step(const Prepared& p, const Step& step, std::string_view failed) {
    if (failed.empty()) {
        return append_lines(p.git_dir / step.mark, {}, {step.line});
    }
    if (step.heavy && p.setup) {
        return std::unexpected(setup_failed(p.wt.path, *p.setup, failed));
    }
    return std::unexpected(submodules_failed(
        p.wt.path, step.fix, tail(failed, 300) + (step.left.empty() ? "" : "; " + step.left)));
}

} // namespace

std::expected<Worktree, Error> ensure_worktree(const fs::path& repo_root,
                                               std::string_view name,
                                               const RunCommand& run,
                                               const RunCommand& setup_run,
                                               const config::Scrubber* known,
                                               const RunCommand& checkout) {
    auto prepared = prepare_worktree(repo_root, name, run, checkout);
    if (!prepared) {
        return std::unexpected(std::move(prepared.error()));
    }
    if (prepared->shared) { // another name never waits: each has a git dir of its own
        prepared->making = lock_dir(prepared->git_dir);
    }
    for (;;) {
        const auto step = next_step(*prepared, run);
        if (!step) {
            return std::unexpected(step.error());
        }
        if (step->mark.empty()) {
            break;
        }
        std::string why;
        if (!step->argv.empty()) {
            if (const auto r = setup_run(step->argv, prepared->wt.path); !r) {
                why = r.error();
            } else if (r->exit != 0) {
                why = last_words(r->out, r->err.shown(), known);
            }
        }
        if (auto ok = end_step(*prepared, *step, why); !ok) {
            return std::unexpected(ok.error());
        }
    }
    return std::move(prepared->wt);
}

std::optional<std::string> work_left(const fs::path& tree, const RunCommand& run) {
    const auto root = main_checkout(tree, run);
    const auto branch = git_ok(run, tree, {"branch", "--show-current"});
    const auto status = git_ok(run, tree, {"status", "--porcelain", "--untracked-files=all"});
    if (!branch || !status) {
        return std::nullopt; // no git to ask: nothing is known, so nothing is claimed
    }
    const auto counted = [](auto n, std::string_view one) {
        return std::format("{} {}{}", n, one, n == 1 ? "" : "s");
    };
    std::string left;
    if (const auto files = std::ranges::count(*status, '\n'); files > 0) {
        left = counted(files, "file") + " not committed";
    }
    // Against what the remote has, else what the user's own checkout is on.
    auto base = worktrees::base_ref(root, {}, run);
    const std::string shown = base.value_or("your checkout");
    if (!base) {
        if (auto head = git_ok(run, root, {"rev-parse", "HEAD"})) {
            base = std::string{trim(*head)};
        }
    }
    const auto ahead =
        base ? git_ok(run, tree, {"rev-list", "--count", std::format("{}..HEAD", *base)})
             : std::expected<std::string, Error>{"0"};
    const auto there = base ? worktrees::landed(run, tree, "HEAD", *base) : false;
    if (const auto commits = ahead ? std::string{trim(*ahead)} : std::string{"0"};
        commits != "0" && !there.value_or(false)) {
        left += std::format("{}{} commit{} not in {}",
                            left.empty() ? "" : ", ",
                            commits,
                            commits == "1" ? "" : "s",
                            shown);
    }
    if (left.empty()) {
        return std::nullopt;
    }
    const auto name = trim(*branch);
    return std::format("{} on {}: {}",
                       tree.lexically_relative(root).generic_string(),
                       name.empty() ? std::string_view{"no branch"} : name,
                       left);
}

std::optional<tools::UniqueFd> hold_live(const fs::path& dir) {
    tools::UniqueFd fd(::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (fd.get() < 0) {
        return std::nullopt;
    }
    int locked = ::flock(fd.get(), LOCK_SH); // a prune holds LOCK_EX only while it moves one
    while (locked != 0 && errno == EINTR) {
        locked = ::flock(fd.get(), LOCK_SH);
    }
    if (locked != 0) { // NFS: no lock to take; the other checks of a prune still apply
        log::warn(
            "worktrees: cannot lock {}: {}", dir.string(), std::generic_category().message(errno));
    }
    // The lock is on the directory found at the path: one moved away meanwhile is not this one.
    struct stat held{};
    struct stat there{};
    if (::fstat(fd.get(), &held) != 0 || ::stat(dir.c_str(), &there) != 0 ||
        held.st_dev != there.st_dev || held.st_ino != there.st_ino) {
        return std::nullopt;
    }
    return fd;
}

namespace {

std::string flat(const Error& e) {
    return e.fix.empty() ? e.message : std::format("{} ({})", e.message, e.fix);
}

// The worktree made ready to use, and the shared flock of its directory that marks it live: the
// lock is taken on the directory found at the path, so one moved away meanwhile is opened again.
struct Opened {
    Prepared prepared;
    std::shared_ptr<tools::UniqueFd> live;
};

std::expected<Opened, std::string> open_locked(const fs::path& root,
                                               const std::string& name,
                                               const RunCommand& run,
                                               const RunCommand& checkout) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        auto prepared = prepare_worktree(root, name, run, checkout);
        if (!prepared) {
            return std::unexpected(flat(prepared.error()));
        }
        if (auto held = hold_live(prepared->wt.path)) {
            return Opened{.prepared = std::move(*prepared),
                          .live = std::make_shared<tools::UniqueFd>(std::move(*held))};
        } // pruned between the two: made again
    }
    return std::unexpected(
        std::format("{} kept being moved away while it was opened: is another lol pruning it?",
                    (root / ".claude" / "worktrees" / name).string()));
}

// One co_spawn for every kind of job: with one of its own, each is some 10 KiB of code.
boost::asio::awaitable<void> run_on(const boost::asio::any_io_executor& pool,
                                    std::function<void()> job) {
    namespace asio = boost::asio;
    co_await asio::co_spawn(
        asio::make_strand(pool),
        [](std::function<void()> f) -> asio::awaitable<void> {
            f();
            co_return;
        }(std::move(job)),
        asio::use_awaitable);
}

template <typename F>
auto on_pool(const boost::asio::any_io_executor& pool, F f)
    -> boost::asio::awaitable<std::invoke_result_t<F&>> {
    // Shared with the job: it may outlive the one that waits for it.
    const auto out = std::make_shared<std::optional<std::invoke_result_t<F&>>>();
    co_await run_on(pool, [out, job = std::move(f)] { out->emplace(job()); });
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access): run_on ends once the job has run
    co_return std::move(**out);
}

} // namespace

boost::asio::awaitable<std::expected<agent::Worktrees::Lease, std::string>>
GitWorktrees::open(std::string name) {
    namespace asio = boost::asio;
    auto opened = co_await on_pool(blocking_,
                                   [root = repo_root_, n = name, run = run_, checkout = checkout_] {
                                       return open_locked(root, n, run, checkout);
                                   });
    if (!opened) {
        co_return std::unexpected(std::move(opened.error()));
    }
    const auto p = std::make_shared<Prepared>(std::move(opened->prepared));
    if (p->shared) {
        // A `lol -w` or another worker of the same name makes it ready: polled, so no thread waits.
        // Before a heavy slot, as there: with one slot, each would else have what the other waits
        // for.
        p->making = tools::UniqueFd(::open(p->git_dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        asio::steady_timer pause(co_await asio::this_coro::executor);
        while (p->making.get() >= 0 && ::flock(p->making.get(), LOCK_EX | LOCK_NB) != 0 &&
               (errno == EWOULDBLOCK || errno == EINTR)) {
            pause.expires_after(std::chrono::milliseconds{200});
            co_await pause.async_wait(asio::use_awaitable);
        }
    }
    for (;;) {
        auto step = co_await on_pool(blocking_, [p, run = run_] { return next_step(*p, run); });
        if (!step) {
            co_return std::unexpected(flat(step.error()));
        }
        if (step->mark.empty()) {
            break;
        }
        // A build waits for a heavy slot like any other, and is a child of the io thread: no thread
        // of the pool waits for it.
        std::unique_ptr<tools::HeavyLease> slot;
        if (step->heavy && heavy_ != nullptr) {
            auto got = co_await heavy_->acquire(std::format("worktree setup {}", name), {});
            if (!got) {
                co_return std::unexpected(std::move(got.error()));
            }
            slot = std::move(*got);
        }
        std::string why;
        if (!step->argv.empty()) {
            tools::SpawnSpec spec;
            spec.argv = step->argv;
            spec.cwd = p->wt.path;
            spec.env = tools::child_environment(
                {.strip = secrets_ != nullptr ? secrets_->names() : std::vector<std::string>{}});
            spec.separate_stderr = true;
            spec.hooks = hooks_;
            const auto* const known = scrubber_ ? scrubber_() : nullptr;
            const auto r =
                co_await tools::run_command(std::move(spec), known, kSetupOutput, kSetupTimeout);
            if (!r) {
                why = r.error();
            } else if (r->exit_code != 0) {
                why = last_words(r->out, r->err.shown(), known);
            }
        }
        if (auto ok = end_step(*p, *step, why); !ok) {
            co_return std::unexpected(flat(ok.error()));
        }
    }
    co_return agent::Worktrees::Lease{.path = std::move(p->wt.path),
                                      .hold = std::move(opened->live)};
}

boost::asio::awaitable<std::expected<std::string, std::string>>
GitWorktrees::restack(fs::path tree, std::string base, MergedPr merged) {
    auto done =
        co_await on_pool(blocking_, [t = std::move(tree), base, m = std::move(merged), run = run_] {
            return restack_worktree(t, base, m, run);
        });
    if (!done) {
        co_return std::unexpected(flat(done.error()));
    }
    switch (*done) {
    case Restacked::not_stacked:
        co_return std::string{"not stacked on it: nothing to do"};
    case Restacked::merged:
        co_return std::format("{} merged in", base);
    }
    co_return std::string{};
}

} // namespace lol::app
