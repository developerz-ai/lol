#include "lol/app/worktree_git.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <fstream>
#include <iterator>
#include <ranges>
#include <span>
#include <system_error>

namespace lol::app::worktrees {

namespace fs = std::filesystem;

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) {
        s.remove_suffix(1);
    }
    return s;
}

std::string tail(std::string_view text, std::size_t max) {
    return std::string{text.size() > max ? text.substr(text.size() - max) : text};
}

std::expected<CommandResult, Error>
git(const RunCommand& run, const fs::path& dir, const std::vector<std::string>& args) {
    std::vector<std::string> argv{"git", "-C", dir.string()};
    argv.insert(argv.end(), args.begin(), args.end());
    auto r = run(argv, dir);
    if (!r) {
        return std::unexpected(Error{.exit = Exit::stopped,
                                     .message = std::format("cannot run git: {}", r.error()),
                                     .fix = "install git and put it on PATH"});
    }
    return std::move(*r);
}

std::expected<CommandResult, Error>
git(const RunCommand& run, const fs::path& dir, std::initializer_list<std::string_view> args) {
    return git(run, dir, std::vector<std::string>(args.begin(), args.end()));
}

std::expected<std::string, Error>
git_ok(const RunCommand& run, const fs::path& dir, std::initializer_list<std::string_view> args) {
    auto r = git(run, dir, args);
    if (!r) {
        return std::unexpected(r.error());
    }
    if (r->exit != 0) {
        std::string cmd = "git";
        for (const auto a : args) {
            cmd += ' ';
            cmd += a;
        }
        return std::unexpected(
            Error{.exit = Exit::stopped,
                  .message = std::format("{} failed: {}", cmd, trim(tail(r->err))),
                  .fix = {}});
    }
    return std::move(r->out);
}

std::expected<std::optional<fs::path>, Error>
rev_parse_path(const RunCommand& run, const fs::path& dir, std::string_view what) {
    auto r = git(run, dir, {"rev-parse", "--path-format=absolute", what});
    if (!r) {
        return std::unexpected(r.error());
    }
    if (r->exit != 0) {
        return std::nullopt;
    }
    return fs::path{std::string{trim(r->out)}};
}

std::expected<bool, Error>
is_ancestor(const RunCommand& run, const fs::path& dir, std::string_view a, std::string_view b) {
    auto r = git(run, dir, {"merge-base", "--is-ancestor", a, b});
    if (!r) {
        return std::unexpected(r.error());
    }
    return r->exit == 0;
}

std::expected<std::string, Error> read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::unexpected(Error{.exit = Exit::stopped,
                                     .message = std::format("cannot read {}", path.string()),
                                     .fix = {}});
    }
    return std::string(std::istreambuf_iterator<char>(in), {});
}

std::expected<std::string, Error> read_if_exists(const fs::path& path) {
    if (!fs::exists(path)) {
        return std::string{};
    }
    return read_file(path);
}

std::expected<void, Error> append_lines(const fs::path& file,
                                        std::string_view existing,
                                        const std::vector<std::string_view>& lines) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::app);
    if (!ec && !existing.empty() && existing.back() != '\n') {
        out << '\n';
    }
    for (const auto line : lines) {
        out << line << '\n';
    }
    if (ec || !out) {
        return std::unexpected(Error{.exit = Exit::stopped,
                                     .message = std::format("cannot write {}", file.string()),
                                     .fix = {}});
    }
    return {};
}

std::string shell_word(const std::string& text) {
    const bool plain = std::ranges::all_of(text, [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
               std::string_view{"/._-"}.contains(c);
    });
    if (plain && !text.empty()) {
        return text;
    }
    std::string quoted = "'";
    for (const char c : text) {
        quoted += c == '\'' ? std::string{R"('\'')"} : std::string(1, c);
    }
    return quoted + "'";
}

fs::path main_checkout(const fs::path& dir, const RunCommand& run) {
    // A path git names for `dir`, or nothing when git cannot say.
    const auto path_of = [&run](const fs::path& at,
                                std::string_view what) -> std::optional<fs::path> {
        auto found = rev_parse_path(run, at, what);
        return found ? std::move(*found) : std::nullopt;
    };
    const auto git_dir = path_of(dir, "--git-common-dir");
    const auto top = path_of(dir, "--show-toplevel");
    if (!git_dir || !top) {
        return dir;
    }
    if (path_of(dir, "--git-dir") == git_dir) {
        return *top; // no linked worktree
    }
    std::error_code ec;
    auto checkout = git_dir->filename() == ".git" ? git_dir->parent_path() : dir;
    // To the outermost: a worktree can hold another one.
    for (auto at = *top; at.has_relative_path(); at = at.parent_path()) {
        if (at.filename() != "worktrees" || at.parent_path().filename() != ".claude") {
            continue;
        }
        const auto candidate = at.parent_path().parent_path();
        if (const auto theirs = path_of(candidate, "--git-common-dir");
            theirs && fs::equivalent(*theirs, *git_dir, ec)) {
            checkout = candidate;
        }
    }
    return checkout;
}

std::expected<std::vector<Listed>, Error> list_worktrees(const fs::path& dir,
                                                         const RunCommand& run) {
    // -z: a line break in a path ends no line.
    auto out = git_ok(run, dir, {"worktree", "list", "--porcelain", "-z"});
    if (!out) {
        return std::unexpected(out.error());
    }
    std::vector<Listed> listed;
    for (const auto part : std::views::split(std::string_view{*out}, '\0')) {
        const std::string_view line{part};
        if (line.starts_with("worktree ")) {
            listed.push_back(Listed{.path = fs::path{line.substr(9)}, .head = {}, .branch = {}});
        } else if (!listed.empty() && line.starts_with("HEAD ")) {
            listed.back().head = line.substr(5);
        } else if (!listed.empty() && line.starts_with("branch refs/heads/")) {
            listed.back().branch = line.substr(18);
        }
    }
    return listed;
}

std::optional<std::string> merge_head(const fs::path& tree, const RunCommand& run) {
    const auto r = git(run, tree, {"rev-parse", "--verify", "--quiet", "MERGE_HEAD"});
    return r && r->exit == 0 ? std::optional{std::string{trim(r->out)}} : std::nullopt;
}

std::optional<std::string>
base_ref(const fs::path& root, const std::string& named, const RunCommand& run) {
    if (!named.empty()) {
        return named;
    }
    auto r = git(run, root, {"rev-parse", "--abbrev-ref", "origin/HEAD"});
    if (r && r->exit == 0 && !trim(r->out).empty()) {
        return std::string{trim(r->out)};
    }
    // A clone sets origin/HEAD; a remote added by hand may not: its main or master then.
    for (const auto* guess : {"origin/main", "origin/master"}) {
        auto g = git(run, root, {"rev-parse", "--verify", "--quiet", guess});
        if (g && g->exit == 0) {
            return std::string{guess};
        }
    }
    return std::nullopt;
}

bool has_own_commits(const fs::path& tree, const std::string& branch, const RunCommand& run) {
    auto log = git(run, tree, {"reflog", "show", "--format=%H", "refs/heads/" + branch});
    if (!log || log->exit != 0) {
        return false; // no reflog to tell: kept
    }
    return std::ranges::count(log->out, '\n') >= 2;
}

} // namespace lol::app::worktrees
