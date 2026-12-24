// Seeded walks over the worktrees of one repository, with real git: they are opened, worked in,
// landed, squashed, held, pruned, emptied and followed in any order, lol is killed between any two
// of its git calls, another lol opens, prunes or commits between two others, and the clock moves by
// hours or by days. After each step the walk checks what
// holds whatever happened: a commit made is still in git, a file nobody else has is still where it
// was saved, what is held did not move, and a name that opens opens whole.
//
// `LOL_WALK_SEED=<n>` runs just that one walk, and a failure prints its seed and what happened.
#include "lol/app/worktree.hpp"
#include "lol/app/worktree_git.hpp"

#include "support/app_fakes.hpp"
#include "support/worktree_fixture.hpp"
#include <fcntl.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::app;
using namespace lol::app::test;

namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

struct Killed {
    std::string call;
};

class Walk {
public:
    explicit Walk(std::uint32_t seed) : rng_(seed) { said(std::format("seed {}", seed)); }

    void step() {
        const auto name = std::string{kNames.at(pick(kNames.size()))};
        const auto tree = home() / name;
        const bool there = fs::exists(tree);
        switch (pick(16)) {
        case 0:
        case 1:
        case 2:
            open(name);
            break;
        case 3:
        case 4:
            if (there) {
                commit(tree);
            }
            break;
        case 5:
            if (there) {
                keep(tree / std::format("notes {}.txt", ++made_), "untracked");
            }
            break;
        case 6:
            if (there) {
                keep(tree / std::format("build/only-{}", ++made_), "ignored");
            }
            break;
        case 7:
            if (there) {
                said("scratch in " + name);
                write_file(tree / "tmp/lol/run.log", "made again by the next run\n");
            }
            break;
        case 8:
            if (there) {
                tidy(tree);
            }
            break;
        case 9:
        case 10:
            if (there) {
                land(tree);
            }
            break;
        case 11:
            if (there) {
                stray(tree);
            }
            break;
        case 12:
            hold(tree);
            break;
        case 13:
            if (there) {
                follow(tree);
            }
            break;
        default:
            prune();
        }
        check();
    }

    [[nodiscard]] const std::string& log() const { return log_; }

private:
    static constexpr std::array<std::string_view, 3> kNames{"a", "b.b", "c-c"};

    std::size_t pick(std::size_t n) {
        return std::uniform_int_distribution<std::size_t>{0, n - 1}(rng_);
    }

    void said(const std::string& what) { log_ += what + "\n"; }

    [[nodiscard]] fs::path home() const { return p_.root / ".claude/worktrees"; }

    // git, for a lol that is killed before one of its next calls one time in three, and as often
    // has company before one.
    RunCommand mortal() {
        auto left = pick(3) == 0 ? std::optional{pick(25)} : std::nullopt;
        auto alone = pick(3) == 0 ? std::optional{pick(25)} : std::nullopt;
        return [this, left, alone](std::span<const std::string> argv, const fs::path& cwd) mutable {
            if (left && (*left)-- == 0) {
                throw Killed{argv.back()};
            }
            if (alone && (*alone)-- == 0) {
                company(argv.back());
            }
            return p_.git.runner()(argv, cwd);
        };
    }

    // What another lol, or its agent, does between two git calls of the one at work.
    void company(const std::string& before) {
        if (busy_) {
            return; // two are enough
        }
        busy_ = true;
        said("  meanwhile, before git " + before + ":");
        const auto name = std::string{kNames.at(pick(kNames.size()))};
        switch (pick(3)) {
        case 0:
            // It would wait for one that is opening.
            if (lol::app::worktrees::lock_unless_live(lol::tools::UniqueFd(
                    ::open(home().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)))) {
                open(name);
            }
            break;
        case 1:
            if (fs::exists(home() / name)) {
                commit(home() / name);
            }
            break;
        default:
            prune();
        }
        said("  and on");
        busy_ = false;
    }

    void open(const std::string& name) {
        said("open " + name);
        const auto run = mortal();
        try {
            const auto wt = ensure_worktree(p_.root, name, run, run);
            if (!wt) {
                said("  refused: " + wt.error().message);
                // The one reason there is: a commit was made on no branch in it.
                REQUIRE(wt.error().message.contains("a detached HEAD"));
                return;
            }
            REQUIRE(p_.git.git(wt->path, {"branch", "--show-current"}) == "lol/" + name + "\n");
            REQUIRE(p_.git.git(wt->path, {"ls-files", "--deleted"}).empty());
        } catch (const Killed& killed) { // the next one goes on
            said("  killed before git " + killed.call);
        }
    }

    void commit(const fs::path& tree) {
        const auto name = std::format("work-{}.txt", ++made_);
        said(std::format("commit {} in {}", name, tree.filename().string()));
        write_file(tree / name, "work\n");
        p_.git.git(tree, {"add", "--", name});
        p_.git.git(tree, {"commit", "-q", "-m", name});
        commits_.insert(p_.head(tree));
    }

    void keep(const fs::path& file, std::string_view kind) {
        said(std::format("{} {}", kind, file.lexically_relative(home()).string()));
        write_file(file, std::format("found nowhere else {}\n", made_));
        files_.insert(file);
    }

    // The user puts it in order: what lay around in it is no more.
    void tidy(const fs::path& tree) {
        said("tidy " + tree.filename().string());
        std::erase_if(files_, [&tree](const fs::path& file) {
            const bool in = !file.lexically_relative(tree).native().starts_with("..");
            if (in) {
                fs::remove(file);
            }
            return in;
        });
    }

    void land(const fs::path& tree) {
        const auto branch = p_.git.git(tree, {"branch", "--show-current"});
        if (branch.empty() || p_.head(tree) == p_.head(p_.root)) {
            return; // no PR has nothing in it
        }
        if (pick(2) == 0) {
            said("land " + tree.filename().string());
            p_.land(tree);
        } else {
            said("land squashed " + tree.filename().string());
            const auto head = p_.head(tree);
            p_.squash(tree);
            squashed_.push_back(head);
        }
        p_.git.git(p_.root, {"push", "-q", "origin", "main"});
    }

    // A commit on no branch, and back again: only the worktree's own history has it.
    void stray(const fs::path& tree) {
        const auto branch = p_.git.git(tree, {"branch", "--show-current"});
        if (branch.empty()) {
            said("back on its branch, " + tree.filename().string());
            p_.git.git(tree, {"checkout", "-q", "lol/" + tree.filename().string()});
            return;
        }
        said("stray commit in " + tree.filename().string());
        p_.git.git(tree, {"checkout", "-q", "--detach"});
        commit(tree);
        if (pick(3) != 0) {
            p_.git.git(tree, {"checkout", "-q", branch.substr(0, branch.size() - 1)});
        }
    }

    void hold(const fs::path& tree) {
        const auto name = tree.filename().string();
        if (held_.erase(name) != 0) {
            said("let go of " + name);
        } else if (auto lease = hold_live(tree)) {
            said("hold " + name);
            held_.emplace(name, std::move(*lease));
        }
    }

    void follow(const fs::path& tree) {
        if (squashed_.empty()) {
            return;
        }
        said("follow a merged PR in " + tree.filename().string());
        const auto before = p_.head(tree);
        const auto done = restack_worktree(
            tree, "main", {.head = squashed_[pick(squashed_.size())]}, p_.git.runner());
        said("  " + (done ? std::string{*done == Restacked::merged ? "merged" : "not stacked"}
                          : done.error().message));
        REQUIRE(p_.git.git(tree, {"merge-base", before, "HEAD"}) == before + "\n");
    }

    void prune() {
        now_ += pick(2) == 0 ? 1h : 25h;
        said(std::format("prune, {:%F %H}h", std::chrono::floor<std::chrono::hours>(now_)));
        PruneOptions options;
        options.base = "origin/main";
        options.now = now_;
        try {
            const auto report = prune_worktrees(p_.root, options, mortal());
            if (!report) {
                FAIL(report.error().message);
            }
            for (const auto& path : report->quarantined) {
                said("  trashed " + path.filename().string());
            }
            for (const auto& path : report->emptied) {
                said("  emptied " + path.filename().string());
            }
        } catch (const Killed& killed) { // the next one goes on
            said("  killed before git " + killed.call);
        }
    }

    void check() {
        for (const auto& file : files_) {
            INFO("only copy " << file.lexically_relative(home()).string());
            REQUIRE(fs::exists(file));
        }
        for (const auto& [name, lease] : held_) {
            INFO("held " << name);
            REQUIRE(fs::exists(home() / name / "README.md"));
        }
        if (!commits_.empty()) {
            const auto known = p_.git.git(p_.root, {"rev-list", "--all", "--reflog"});
            for (const auto& commit : commits_) {
                INFO("commit " << commit);
                REQUIRE(known.contains(commit));
            }
        }
    }

    Pruning p_;
    std::mt19937 rng_; // the same numbers everywhere
    std::string log_;
    std::size_t made_ = 0;
    bool busy_ = false; // company is there
    std::set<std::string> commits_;
    std::vector<std::string> squashed_; // heads of PRs as they merged
    std::set<fs::path> files_;
    std::map<std::string, lol::tools::UniqueFd> held_;
    std::chrono::system_clock::time_point now_ = std::chrono::system_clock::now();
};

std::optional<std::uint32_t> asked_seed() {
    const char* const set = std::getenv("LOL_WALK_SEED"); // NOLINT(concurrency-mt-unsafe)
    if (set == nullptr) {
        return std::nullopt;
    }
    const std::string_view text{set};
    std::uint32_t seed = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), seed);
    return ec == std::errc{} && end == text.data() + text.size() ? std::optional{seed}
                                                                 : std::nullopt;
}

void walk(std::uint32_t seed, int steps) {
    Walk w(seed);
    for (int i = 0; i < steps; ++i) {
        INFO(w.log());
        w.step();
    }
}

} // namespace

TEST_CASE("app: worktrees walked at random lose no commit and no only copy", "[app][worktree]") {
    if (const auto seed = asked_seed()) {
        walk(*seed, 60);
        return;
    }
    for (std::uint32_t seed = 1; seed <= 3; ++seed) {
        walk(seed, 25);
    }
}

TEST_CASE("app: worktrees walked at random for a minute lose nothing",
          "[app][worktree][slow][nightly]") {
    const auto until = std::chrono::steady_clock::now() + 1min;
    std::uint32_t seed = 1000;
    while (std::chrono::steady_clock::now() < until) {
        walk(seed++, 60);
    }
    WARN("walks: " << seed - 1000);
}
