#pragma once

// Test doubles for src/lol/app: a temp git repo, a recording command runner, and RunFacts over
// checkouts in memory.

#include "lol/app/command.hpp"
#include "lol/app/run_facts.hpp"
#include "lol/app/tree_print.hpp"

#include "support/temp_dir.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::app::test {

using TempDir = lol::test::TempDir;

inline void write_file(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << text;
    if (!out) {
        throw std::runtime_error("cannot write " + path.string());
    }
}

// Runs git for real, in a sealed config (no global/system config, fixed identity, no inherited
// repository overrides), recording
// every argv. Git is local and fast: no network, no fake needed for its semantics.
class GitRunner {
public:
    explicit GitRunner(std::filesystem::path home) : home_(std::move(home)) {}

    [[nodiscard]] RunCommand runner() {
        return [this](std::span<const std::string> argv, const std::filesystem::path& cwd) {
            calls.emplace_back(argv.begin(), argv.end());
            // An outer git (a hook, a developer's GIT_DIR) must not redirect the fixture's git
            // to another repository or index.
            std::vector<std::string> wrapped{"env",
                                             "-u",
                                             "GIT_DIR",
                                             "-u",
                                             "GIT_WORK_TREE",
                                             "-u",
                                             "GIT_INDEX_FILE",
                                             "-u",
                                             "GIT_OBJECT_DIRECTORY",
                                             "-u",
                                             "GIT_ALTERNATE_OBJECT_DIRECTORIES",
                                             "-u",
                                             "GIT_COMMON_DIR",
                                             "-u",
                                             "GIT_NAMESPACE",
                                             "-u",
                                             "GIT_PREFIX",
                                             "GIT_CONFIG_NOSYSTEM=1",
                                             "GIT_CONFIG_GLOBAL=" + (home_ / ".gitconfig").string(),
                                             // No upkeep behind a test's back: git 2.47 and on
                                             // leaves one running after a commit.
                                             "GIT_CONFIG_COUNT=1",
                                             "GIT_CONFIG_KEY_0=maintenance.auto",
                                             "GIT_CONFIG_VALUE_0=false",
                                             "GIT_AUTHOR_NAME=t",
                                             "GIT_AUTHOR_EMAIL=t@example.com",
                                             "GIT_COMMITTER_NAME=t",
                                             "GIT_COMMITTER_EMAIL=t@example.com"};
            wrapped.insert(wrapped.end(), argv.begin(), argv.end());
            return run_command(wrapped, cwd);
        };
    }

    // Runs one git command that must succeed; returns stdout.
    std::string git(const std::filesystem::path& dir, std::vector<std::string> args) {
        args.insert(args.begin(), {"git", "-C", dir.string()});
        auto r = runner()(args, dir);
        if (!r || r->exit != 0) {
            std::string cmd; // GCC 14 cannot std::format a vector
            for (const auto& a : args) {
                cmd += a + ' ';
            }
            throw std::runtime_error(
                std::format("{}failed: {}", cmd, r ? r->err.shown() : r.error()));
        }
        return r->out;
    }

    std::vector<std::vector<std::string>> calls;

private:
    std::filesystem::path home_;
};

// A repo with one commit on main at <dir>/repo, optionally with a bare origin at <dir>/origin.git.
inline std::filesystem::path
make_repo(GitRunner& git, const std::filesystem::path& dir, bool origin) {
    const auto root = dir / "repo";
    std::filesystem::create_directories(root);
    git.git(root, {"init", "-q", "-b", "main"});
    write_file(root / "README.md", "# fixture\n");
    git.git(root, {"add", "-A"});
    git.git(root, {"commit", "-q", "-m", "init"});
    if (origin) {
        git.git(dir, {"init", "-q", "--bare", "-b", "main", (dir / "origin.git").string()});
        git.git(root, {"remote", "add", "origin", (dir / "origin.git").string()});
        git.git(root, {"push", "-q", "-u", "origin", "main"});
    }
    return root;
}

// What a pool's function does that ends only when it is told to: the test emits its stop once it
// has `begun`.
class UntilStopped {
public:
    [[nodiscard]] bool begun() const { return begun_; }

    void operator()(const std::stop_token& stop) {
        std::unique_lock lock(mutex_);
        begun_ = true;
        (void)never_.wait(lock, stop, [] { return false; });
    }

private:
    std::mutex mutex_;
    std::condition_variable_any never_;
    std::atomic<bool> begun_ = false;
};

// Checkouts in memory: each by its root, the files in it by path.
class FakeTrees final : public TreeReader {
public:
    using Checkout = std::map<std::string, std::string>;

    std::map<std::string, Checkout> disk{{"/repo", {}}};
    Files in_head;                    // of all of them
    std::optional<std::string> fails; // why no look works
    std::function<void(const std::stop_token&)> on_read;
    std::size_t reads = 0;

    // `path` from `/repo`, or whole; empty content: gone.
    void put(std::string_view path, std::string content) {
        const auto whole = (std::filesystem::path{"/repo"} / path).lexically_normal().string();
        const auto top = top_of(whole);
        disk[top][whole.substr(top.size() + 1)] = std::move(content);
    }

    Told<TreePrint> read(const std::filesystem::path& dir, const Patience& patience) override {
        ++reads;
        if (on_read) {
            on_read(patience.stop);
        }
        if (fails) {
            return std::unexpected(*fails);
        }
        const auto top = top_of(dir.string() + "/");
        if (top.empty()) {
            return std::unexpected(std::string{"this folder is not in a git repository"});
        }
        // The same files have the same print, as with git.
        const auto at = std::ranges::find(seen_, disk[top]);
        const auto number = std::ranges::distance(seen_.begin(), at);
        if (at == seen_.end()) {
            seen_.push_back(disk[top]);
        }
        return TreePrint{.top = top, .tree = std::to_string(number)};
    }

    Told<Files>
    changed(const TreePrint& from, const TreePrint& to, const Patience& /*patience*/) override {
        if (from.top != to.top) {
            return std::unexpected(std::string{"its checkout was made or removed since"});
        }
        auto was = seen_.at(std::stoul(from.tree));
        auto is = seen_.at(std::stoul(to.tree));
        Files out;
        for (const auto& [path, _] : Checkout{was}) {
            is.try_emplace(path);
        }
        for (const auto& [path, content] : is) {
            if (was[path] != content && !path.starts_with("tmp/")) {
                out.insert(path);
            }
        }
        return out;
    }

    Files committed(const std::filesystem::path& /*top*/,
                    const Files& files,
                    const Patience& /*patience*/) override {
        Files out;
        std::ranges::set_intersection(files, in_head, std::inserter(out, out.end()));
        return out;
    }

private:
    [[nodiscard]] std::string top_of(std::string_view path) const {
        std::string top;
        for (const auto& [root, _] : disk) {
            if (path.starts_with(root + "/") && root.size() > top.size()) {
                top = root;
            }
        }
        return top;
    }

    std::vector<Checkout> seen_; // by the number a print names as its tree
};

// RunFacts as the session drives it.
class FactsRig {
public:
    std::chrono::steady_clock::time_point now{};
    std::shared_ptr<RunFacts> facts = std::make_shared<RunFacts>("/repo", [this] { return now; });
    FakeTrees* trees = nullptr;

    FactsRig() {
        auto files = std::make_unique<FakeTrees>();
        trees = files.get();
        facts->read_with(std::move(files));
    }

    // `facts` asks this rig for the time.
    FactsRig(const FactsRig&) = delete;
    FactsRig& operator=(const FactsRig&) = delete;
    FactsRig(FactsRig&&) = delete;
    FactsRig& operator=(FactsRig&&) = delete;
    ~FactsRig() = default;

    provider::ToolCall start(std::string_view agent,
                             std::string name,
                             boost::json::object args,
                             const std::string& cwd = "/repo") {
        provider::ToolCall call;
        call.id = std::to_string(++next_);
        call.name = std::move(name);
        call.args = std::move(args);
        facts->on_tool(agent, call);
        facts->starts(std::string{agent}, call.id, cwd, {});
        return call;
    }

    void end(std::string_view agent,
             const provider::ToolCall& call,
             std::string text = "exit=0 (3 ms)",
             bool error = false) {
        if (const auto* const path = call.args.if_contains("path");
            path != nullptr && (call.name == "edit" || call.name == "write") && !error) {
            trees->put(std::string_view{path->get_string()}, "by call " + call.id);
        }
        facts->ended(std::string{agent}, call.id, text, {});
        facts->on_tool_result(agent,
                              {.call_id = call.id, .content = std::move(text), .is_error = error});
    }

    // `make test`, and how it stands when somebody asks now.
    [[nodiscard]] std::vector<std::string> checks() {
        facts->look({});
        std::vector<std::string> out;
        for (const auto& c : facts->checks()) {
            out.push_back(c.command + standing_text(c.standing));
        }
        return out;
    }

private:
    int next_ = 0;
};

} // namespace lol::app::test
