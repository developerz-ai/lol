#include "lol/guards/git.hpp"

#include "lol/guards/guards.hpp"
#include "lol/tools/fs.hpp"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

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
    GitCall g{.dir = cwd, .sub = {}, .args = {}};
    for (++i; i < w.size(); ++i) {
        const auto& a = w[i];
        if (a == "-C" && i + 1 < w.size()) {
            g.dir = kernel_path(g.dir / w[++i]);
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

std::filesystem::path top_of(const std::filesystem::path& dir) {
    std::error_code ec;
    auto real = std::filesystem::weakly_canonical(dir, ec);
    auto top = checkout_of(real);
    return top.empty() ? real : top;
}

std::vector<std::filesystem::path> pushed_from(std::string_view command,
                                               const std::filesystem::path& cwd) {
    std::vector<std::filesystem::path> out;
    auto dir = cwd;
    for (const auto& w : command_words(command)) {
        if (const auto to = cd_to(w, dir)) {
            dir = *to;
        } else if (const auto g = git_call(w, dir); g && g->sub == "push") {
            out.push_back(top_of(g->dir));
        }
    }
    if (!out.empty()) {
        out.push_back(top_of(cwd));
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
    const auto read = [](const std::filesystem::path& path) {
        std::ifstream in(path);
        std::string line;
        std::getline(in, line);
        return line;
    };
    const auto head = read(git / "HEAD");
    constexpr std::string_view kRef = "ref: ";
    stamp += ' ' + head;
    if (head.starts_with(kRef)) {
        // A linked worktree keeps its branches in the main checkout's git dir.
        const auto common = read(git / "commondir");
        const auto refs = common.empty() ? git : git / common;
        stamp += ' ' + read(refs / head.substr(kRef.size()));
        // Reftables: every change of a branch changes the list of tables.
        stamp += ' ' + tools::read_file(refs / "reftable" / "tables.list").value_or("");
    }
    return stamp;
}

} // namespace lol::guards
