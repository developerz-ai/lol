#include "lol/guards/git.hpp"

#include "lol/guards/guards.hpp"
#include "lol/tools/fs.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace lol::guards {

namespace {

// Where the kernel goes: `link/..` is the directory above the one `link` points to. As it is
// written wherever that is the same.
std::filesystem::path kernel_path(const std::filesystem::path& path) {
    auto plain = path.lexically_normal();
    if (!std::ranges::contains(path, std::filesystem::path(".."))) {
        return plain;
    }
    std::error_code ec;
    auto real = std::filesystem::weakly_canonical(path, ec);
    return ec || real == std::filesystem::weakly_canonical(plain, ec) ? plain : real;
}

} // namespace

std::optional<GitCall> git_call(const Words& w, const std::filesystem::path& cwd) {
    auto i = command_index(w);
    if (i >= w.size() || basename(w[i]) != "git") {
        return std::nullopt;
    }
    GitCall g{.dir = cwd, .dir_known = true, .sub = {}, .args = {}};
    for (++i; i < w.size(); ++i) {
        const auto& a = w[i];
        if (a == "-C" && i + 1 < w.size()) {
            const auto to = named_dir(w[++i], g.dir);
            g.dir_known = g.dir_known && to;
            g.dir = kernel_path(g.dir / to.value_or(w[i]));
        } else if ((a == "-c" || a == "--git-dir" || a == "--work-tree" || a == "--namespace") &&
                   i + 1 < w.size()) {
            ++i;
        } else if (a.starts_with("-")) {
            continue; // --no-pager, -P, --git-dir=…
        } else {
            g.sub = a;
            g.args.assign(w.begin() + static_cast<std::ptrdiff_t>(i) + 1, w.end());
            return g;
        }
    }
    return std::nullopt;
}

bool points_git_elsewhere(const std::string& word) {
    return word.starts_with("GIT_DIR=") || word.starts_with("GIT_WORK_TREE=") ||
           word.starts_with("GIT_INDEX_FILE=");
}

bool under(const std::filesystem::path& p, const std::filesystem::path& dir) {
    auto pi = p.begin();
    for (auto di = dir.begin(); di != dir.end(); ++di, ++pi) {
        if (di->empty()) {
            break; // trailing slash
        }
        if (pi == p.end() || *pi != *di) {
            return false;
        }
    }
    return true;
}

namespace {

// A checkout's own git dir (a worktree's is not the repo's); empty when there is none to find.
std::filesystem::path git_dir(const std::filesystem::path& root) {
    auto git = root / ".git";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(git, ec)) {
        return git;
    }
    auto f = tools::read_file(git);
    if (!f || !f->starts_with("gitdir:")) {
        return {};
    }
    std::string d = f->substr(7);
    std::erase_if(d, [](char c) { return c == '\n' || c == '\r'; });
    const auto first = d.find_first_not_of(' ');
    const std::filesystem::path gd(first == std::string::npos ? std::string() : d.substr(first));
    return gd.is_absolute() ? gd : root / gd;
}

std::string first_line(const std::filesystem::path& path) {
    std::ifstream in(path);
    std::string line;
    std::getline(in, line);
    return line;
}

// Where the branches are: a linked worktree keeps them in the main checkout's git dir.
std::filesystem::path common_dir(const std::filesystem::path& git) {
    const auto common = first_line(git / "commondir");
    return common.empty() ? git : git / common;
}

// As git tells one, a bare repository or a worktree's own as well.
bool is_git_dir(const std::filesystem::path& dir) {
    std::error_code ec;
    const auto has = [&](const char* name) { return std::filesystem::exists(dir / name, ec); };
    return has("HEAD") && (has("commondir") || (has("objects") && has("refs")));
}

} // namespace

std::string read_head_branch(const std::filesystem::path& repo_root) {
    if (repo_root.empty()) {
        return {};
    }
    const auto git = git_dir(repo_root);
    if (git.empty()) {
        return {};
    }
    auto head = tools::read_file(git / "HEAD");
    if (!head) {
        return {};
    }
    constexpr std::string_view kRef = "ref: refs/heads/";
    if (!head->starts_with(kRef)) {
        return {};
    }
    auto b = head->substr(kRef.size());
    while (!b.empty() && (b.back() == '\n' || b.back() == '\r' || b.back() == ' ')) {
        b.pop_back();
    }
    return b;
}

bool default_branch(std::string_view b) {
    return b == "main" || b == "master";
}

std::filesystem::path checkout_of(std::filesystem::path dir) {
    std::error_code ec;
    while (!dir.empty() && !std::filesystem::exists(dir / ".git", ec)) {
        if (!dir.has_relative_path()) {
            return {};
        }
        dir = dir.parent_path();
    }
    return dir;
}

std::filesystem::path repo_of(const std::filesystem::path& dir) {
    std::error_code ec;
    auto real = std::filesystem::weakly_canonical(dir, ec);
    for (auto at = real; !at.empty(); at = at.parent_path()) {
        for (const auto& git : {git_dir(at), at}) {
            if (!git.empty() && is_git_dir(git)) {
                return std::filesystem::weakly_canonical(common_dir(git), ec);
            }
        }
        if (!at.has_relative_path()) {
            break;
        }
    }
    return real;
}

std::vector<std::filesystem::path> pushed_from(std::string_view command,
                                               const std::filesystem::path& cwd) {
    static constexpr std::array<std::string_view, 6> kMoves{
        "cd", "pushd", "popd", "source", ".", "eval"};
    std::vector<std::filesystem::path> dirs{cwd};
    std::vector<std::filesystem::path> out;
    bool known = true;
    for (const auto& w : simple_commands(command)) {
        known = known && std::ranges::none_of(w, points_git_elsewhere);
        if (const auto to = cd_to(w, cwd)) {
            known = known && dirs.size() == 1; // a second one starts who knows where
            dirs.push_back(*to);
            continue;
        }
        const auto i = command_index(w);
        known = known && (i >= w.size() || !std::ranges::contains(kMoves, basename(w[i])));
        for (const auto& dir : dirs) {
            const auto g = git_call(w, dir);
            if (!g || g->sub != "push") {
                break;
            }
            known = known && g->dir_known && std::ranges::none_of(w, [](const std::string& a) {
                        return a.starts_with("--git-dir");
                    });
            out.push_back(repo_of(g->dir));
        }
    }
    if (!out.empty() && !known) {
        out.assign(1, {});
    }
    return out;
}

std::string head_stamp(std::filesystem::path dir) {
    std::error_code ec;
    while (!std::filesystem::exists(dir / ".git", ec)) {
        if (!dir.has_relative_path()) {
            return {};
        }
        dir = dir.parent_path();
    }
    const auto git = git_dir(dir);
    const auto size = std::filesystem::file_size(git / "logs" / "HEAD", ec);
    std::string stamp = ec ? std::string{} : std::to_string(size);
    // Without a reflog (core.logAllRefUpdates off): HEAD and the commit of the branch it names.
    const auto head = first_line(git / "HEAD");
    constexpr std::string_view kRef = "ref: ";
    stamp += ' ' + head;
    if (head.starts_with(kRef)) {
        const auto refs = common_dir(git);
        stamp += ' ' + first_line(refs / head.substr(kRef.size()));
        // Reftables: every change of a branch changes the list of tables.
        stamp += ' ' + tools::read_file(refs / "reftable" / "tables.list").value_or("");
    }
    return stamp;
}

} // namespace lol::guards
