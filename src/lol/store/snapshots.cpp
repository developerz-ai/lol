#include "lol/store/snapshots.hpp"

#include <charconv>
#include <format>
#include <string_view>

namespace lol::store {

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kRefPrefix = "refs/lol/";

std::string trimmed(std::string_view s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) {
        s.remove_suffix(1);
    }
    return std::string(s);
}

std::vector<std::string_view> split(std::string_view s, char sep) {
    std::vector<std::string_view> parts;
    while (!s.empty()) {
        const auto end = s.find(sep);
        parts.push_back(s.substr(0, end));
        if (end == std::string_view::npos) {
            break;
        }
        s.remove_prefix(end + 1);
    }
    return parts;
}

} // namespace

Snapshots::Snapshots(Runner& runner, fs::path git_dir, fs::path work_tree)
    : runner_(&runner), git_dir_(std::move(git_dir)), work_tree_(std::move(work_tree)) {
}

Snapshots Snapshots::for_repo(Runner& runner, const Paths& paths, const fs::path& repo_root) {
    return {runner, paths.snapshots() / (repo_hash(repo_root.string()) + ".git"), repo_root};
}

Result<Output> Snapshots::git(std::vector<std::string> args) {
    std::vector<std::string> argv{"git",
                                  "-c",
                                  "user.name=lol",
                                  "-c",
                                  "user.email=lol@localhost",
                                  "-c",
                                  "core.autocrlf=false",
                                  "-c",
                                  "gc.auto=0",
                                  "--git-dir=" + git_dir_.string(),
                                  "--work-tree=" + work_tree_.string()};
    argv.insert(
        argv.end(), std::make_move_iterator(args.begin()), std::make_move_iterator(args.end()));
    return run_checked(*runner_, argv, work_tree_);
}

Result<void> Snapshots::ensure_init() {
    std::error_code ec;
    if (fs::exists(git_dir_ / "HEAD", ec)) {
        return {};
    }
    fs::create_directories(git_dir_.parent_path(), ec);
    if (ec) {
        return fail(
            Code::io,
            std::format("cannot create {}: {}", git_dir_.parent_path().string(), ec.message()));
    }
    auto init =
        run_checked(*runner_, {"git", "init", "--bare", "--quiet", git_dir_.string()}, work_tree_);
    if (!init) {
        return std::unexpected(init.error());
    }
    return {};
}

Result<std::string> Snapshots::take(std::int64_t session_id) {
    if (auto ready = ensure_init(); !ready) {
        return std::unexpected(ready.error());
    }
    if (auto added = git({"add", "-A", "--ignore-errors", "."}); !added) {
        return std::unexpected(added.error());
    }
    auto tree = git({"write-tree"});
    if (!tree) {
        return std::unexpected(tree.error());
    }
    const std::string tree_id = trimmed(tree->out);
    const std::string ref = std::format("{}{}", kRefPrefix, session_id);

    std::vector<std::string> commit_args{"commit-tree", tree_id, "-m", "lol snapshot"};
    auto parent = runner_->run(
        {"git", "--git-dir=" + git_dir_.string(), "rev-parse", "--verify", "--quiet", ref},
        work_tree_);
    if (!parent) {
        return std::unexpected(parent.error());
    }
    if (parent->exit_code == 0) {
        commit_args.emplace_back("-p");
        commit_args.push_back(trimmed(parent->out));
    }
    auto commit = git(std::move(commit_args));
    if (!commit) {
        return std::unexpected(commit.error());
    }
    if (auto updated = git({"update-ref", ref, trimmed(commit->out)}); !updated) {
        return std::unexpected(updated.error());
    }
    return tree_id;
}

Result<std::vector<std::string>> Snapshots::undo(const std::string& before,
                                                 const std::string& after) {
    auto diff = git({"diff-tree", "-r", "-z", "--no-renames", "--name-status", before, after});
    if (!diff) {
        return std::unexpected(diff.error());
    }
    std::vector<std::string> restore;
    std::vector<std::string> remove;
    const auto fields = split(diff->out, '\0');
    for (std::size_t i = 0; i + 1 < fields.size(); i += 2) {
        const std::string_view status = fields[i];
        std::string path(fields[i + 1]);
        if (status == "A") {
            remove.push_back(std::move(path));
        } else {
            restore.push_back(std::move(path));
        }
    }
    for (const std::string& path : remove) {
        std::error_code ec;
        fs::remove(work_tree_ / path, ec);
        if (ec) {
            return fail(Code::io, std::format("cannot remove {}: {}", path, ec.message()));
        }
    }
    if (!restore.empty()) {
        if (auto read = git({"read-tree", before}); !read) {
            return std::unexpected(read.error());
        }
        std::vector<std::string> checkout{"checkout-index", "-f", "--"};
        checkout.insert(checkout.end(), restore.begin(), restore.end());
        if (auto done = git(std::move(checkout)); !done) {
            return std::unexpected(done.error());
        }
    }
    std::vector<std::string> touched = std::move(restore);
    touched.insert(touched.end(), remove.begin(), remove.end());
    return touched;
}

Result<void> Snapshots::drop_session(std::int64_t session_id) {
    std::error_code ec;
    if (!fs::exists(git_dir_ / "HEAD", ec)) {
        return {};
    }
    auto done = git({"update-ref", "-d", std::format("{}{}", kRefPrefix, session_id)});
    if (!done) {
        return std::unexpected(done.error());
    }
    return {};
}

Result<std::vector<std::int64_t>> Snapshots::sessions() {
    std::error_code ec;
    if (!fs::exists(git_dir_ / "HEAD", ec)) {
        return std::vector<std::int64_t>{};
    }
    auto refs = git({"for-each-ref", "--format=%(refname)", std::string(kRefPrefix)});
    if (!refs) {
        return std::unexpected(refs.error());
    }
    std::vector<std::int64_t> ids;
    for (std::string_view line : split(refs->out, '\n')) {
        if (!line.starts_with(kRefPrefix)) {
            continue;
        }
        line.remove_prefix(kRefPrefix.size());
        std::int64_t id = 0;
        const auto [ptr, err] = std::from_chars(line.data(), line.data() + line.size(), id);
        if (err == std::errc{} && ptr == line.data() + line.size()) {
            ids.push_back(id);
        }
    }
    return ids;
}

Result<void> Snapshots::gc() {
    auto done = git({"gc", "--prune=now", "--quiet"});
    if (!done) {
        return std::unexpected(done.error());
    }
    return {};
}

} // namespace lol::store
