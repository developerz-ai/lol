// A repo with worktrees to prune: what app_worktree_prune_test.cpp and app_worktree_trash_test.cpp
// share.
#pragma once

#include "lol/app/worktree.hpp"
#include "lol/os/file.hpp"

#include "support/app_fakes.hpp"
#include <fcntl.h>
#include <sys/stat.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::app::test {

inline std::string slurp(const std::filesystem::path& p) {
    std::ifstream in(p);
    return {std::istreambuf_iterator<char>(in), {}};
}

// One line of a .ninja_log for the output `out` of the build tree `dir`, as Ninja writes it: the
// command took 10 ms and wrote it at the end.
inline std::string ninja_line(const std::filesystem::path& dir, const std::string& out) {
    struct stat st{};
    REQUIRE(::lstat((dir / out).c_str(), &st) == 0);
    const auto ns = (std::int64_t{st.st_mtim.tv_sec} * 1'000'000'000) + st.st_mtim.tv_nsec;
    return std::format("10\t20\t{}\t{}\t1a2b3c4d\n", ns - 10'000'000, out);
}

// A configured and built CMake tree at `dir`: its own files, and `outputs` as its .ninja_log lists
// them, each written.
inline void cmake_tree(const std::filesystem::path& dir, const std::vector<std::string>& outputs) {
    write_file(dir / "CMakeCache.txt", "CMAKE_GENERATOR:INTERNAL=Ninja\n");
    write_file(dir / "build.ninja", "# generated\n");
    std::string log = "# ninja log v6\n";
    for (const auto& out : outputs) {
        write_file(dir / out, "built");
        log += ninja_line(dir, out);
    }
    write_file(dir / ".ninja_log", log);
}

inline bool same(const std::filesystem::path& a, const std::filesystem::path& b) {
    return std::filesystem::weakly_canonical(a) == std::filesystem::weakly_canonical(b);
}

// Does the filesystem under `dir` say when a file was made? Without it no install is proven.
inline bool tells_births(const std::filesystem::path& dir) {
    return os::born(dir).has_value();
}

// Until what is written next to `p` is younger than `p`: a file's time is a clock tick.
inline void next_tick(const std::filesystem::path& p) {
    struct stat was{};
    struct stat now{};
    REQUIRE(::lstat(p.c_str(), &was) == 0);
    const auto probe = p.parent_path() / "probe";
    do {
        write_file(probe, "x");
        REQUIRE(::lstat(probe.c_str(), &now) == 0);
        std::filesystem::remove(probe);
    } while (std::pair{now.st_ctim.tv_sec, now.st_ctim.tv_nsec} <=
             std::pair{was.st_ctim.tv_sec, was.st_ctim.tv_nsec});
}

inline void patch(const std::filesystem::path& file) {
    std::ofstream(file, std::ios::app) << "// patched by hand\n";
}

// Puts this process back in the directory it is in now, however the test ends.
struct Back {
    std::filesystem::path was = std::filesystem::current_path();

    Back() = default;
    Back(const Back&) = delete;
    Back& operator=(const Back&) = delete;
    Back(Back&&) = delete;
    Back& operator=(Back&&) = delete;

    ~Back() { std::filesystem::current_path(was); }
};

// A repo with a remote that ignores what a build makes, and a worktree per name whose branch
// holds one commit.
struct Pruning {
    TempDir dir;
    GitRunner git{dir.path()};
    std::filesystem::path root = make_repo(git, dir.path(), true);
    std::map<std::string, std::string, std::less<>> env{}; // of the lol that prunes, all of it

    Pruning() {
        write_file(root / ".gitignore", "/build/\n/out/\n/tmp/\n/node_modules/\n.env\n");
        git.git(root, {"add", "-A"});
        git.git(root, {"commit", "-q", "-m", "ignore"});
        git.git(root, {"push", "-q", "origin", "main"});
    }

    // A user who signs, and has git say so in each log it prints (log.showSignature). The base's
    // newest commit is a signed one, too.
    void sign() {
        const auto signer = dir.path() / "signer"; // in gpg's place
        write_file(
            signer,
            "#!/bin/sh\n"
            "case \"$*\" in\n"
            "*--verify*) echo 'gpg: Good signature' >&2 ;;\n"
            "*) cat > /dev/null; printf '\\n[GNUPG:] SIG_CREATED \\n' >&2\n"
            "printf -- '-----BEGIN PGP SIGNATURE-----\\n\\nx\\n-----END PGP SIGNATURE-----\\n' ;;\n"
            "esac\n");
        std::filesystem::permissions(signer, std::filesystem::perms::owner_all);
        write_file(dir.path() / ".gitconfig",
                   "[user]\n\tsigningkey = k\n[commit]\n\tgpgsign = true\n[log]\n\tshowSignature = "
                   "true\n[gpg]\n\tprogram = " +
                       signer.string() + "\n");
        git.git(root, {"commit", "-q", "--allow-empty", "-m", "signed"});
        git.git(root, {"push", "-q", "origin", "main"});
        REQUIRE(git.git(root, {"log", "-1", "--format=%H"}).starts_with("gpg: Good signature"));
    }

    std::filesystem::path worktree(const std::string& name) {
        auto wt = ensure_worktree(root, name, git.runner(), git.runner());
        REQUIRE(wt.has_value());
        write_file(wt->path / (name + ".txt"), name + "\n");
        git.git(wt->path, {"add", "-A"});
        git.git(wt->path, {"commit", "-q", "-m", name});
        return wt->path;
    }

    // Its branch lands on origin/main as it is (a merge that keeps its commits).
    void land(const std::filesystem::path& wt) {
        const auto branch = git.git(wt, {"branch", "--show-current"});
        git.git(root,
                {"merge", "-q", "--no-ff", "-m", "merge", branch.substr(0, branch.size() - 1)});
        git.git(root, {"update-ref", "refs/remotes/origin/main", "main"}); // as a push leaves it
    }

    // It lands as one commit, as lol merges its PRs: the branch's own are in no history of main.
    void squash(const std::filesystem::path& wt) {
        const auto branch = git.git(wt, {"branch", "--show-current"});
        git.git(root, {"merge", "-q", "--squash", branch.substr(0, branch.size() - 1)});
        git.git(root,
                {"commit",
                 "-q",
                 "--allow-empty", // it landed before
                 "-m",
                 branch.substr(0, branch.size() - 1) + " (#1)"});
        git.git(root, {"update-ref", "refs/remotes/origin/main", "main"});
    }

    std::string head(const std::filesystem::path& wt) {
        auto h = git.git(wt, {"rev-parse", "HEAD"});
        return h.substr(0, h.size() - 1);
    }

    PruneReport prune(PruneOptions options = {}) {
        options.base = "origin/main";
        options.env = [this](std::string_view name) {
            const auto it = env.find(name);
            return it != env.end() ? std::optional{it->second} : std::nullopt;
        };
        auto r = prune_worktrees(root, options, git.runner());
        INFO((r ? std::string{} : r.error().message));
        REQUIRE(r.has_value());
        return *r;
    }

    [[nodiscard]] std::string kept_why(const PruneReport& r,
                                       const std::filesystem::path& wt) const {
        for (const auto& [path, why] : r.kept) {
            if (same(path, wt)) {
                return why;
            }
        }
        return {};
    }
};

inline bool listed(const PruneReport& r, const std::filesystem::path& wt) {
    return std::ranges::any_of(r.quarantined, [&](const auto& p) {
        return p.filename().string().ends_with("-" + wt.filename().string());
    });
}

// The start of a second in which nothing under `dir` was written yet, by the disk's clock.
inline std::chrono::system_clock::time_point next_second(const std::filesystem::path& dir) {
    struct stat first{};
    struct stat now{};
    const auto probe = dir / "probe";
    write_file(probe, "x");
    REQUIRE(::lstat(probe.c_str(), &first) == 0);
    do {
        write_file(probe, "y");
        REQUIRE(::lstat(probe.c_str(), &now) == 0);
    } while (now.st_mtim.tv_sec == first.st_mtim.tv_sec);
    std::filesystem::remove(probe);
    return std::chrono::system_clock::from_time_t(now.st_mtim.tv_sec);
}

// `p` itself (a link too) was last written then.
inline void write_time(const std::filesystem::path& p, std::chrono::system_clock::time_point when) {
    const timespec at{.tv_sec = std::chrono::system_clock::to_time_t(when), .tv_nsec = 0};
    const std::array<timespec, 2> times{at, at};
    REQUIRE(::utimensat(AT_FDCWD, p.c_str(), times.data(), AT_SYMLINK_NOFOLLOW) == 0);
}

// Worktrees that lol moved to the trash an hour from now, so that all a test has written by then is
// older than the move, and what it writes `after` it is newer.
struct Trash : Pruning {
    std::chrono::system_clock::time_point moved =
        std::chrono::system_clock::now() + std::chrono::hours{1};
    std::chrono::system_clock::time_point after = moved + std::chrono::hours{1};
    std::chrono::system_clock::time_point next_day = moved + std::chrono::hours{25};

    std::filesystem::path trash(const std::filesystem::path& worktree) {
        land(worktree);
        const auto r = prune({.now = moved});
        INFO(kept_why(r, worktree));
        REQUIRE(r.quarantined.size() == 1);
        return r.quarantined.front();
    }

    // The files left of the worktree at `at`, but its `.git`.
    [[nodiscard]] static std::set<std::string> files(const std::filesystem::path& at) {
        std::set<std::string> out;
        for (const auto& e : std::filesystem::recursive_directory_iterator(at)) {
            if ((e.is_symlink() || !e.is_directory()) && e.path() != at / ".git") {
                out.insert(e.path().lexically_relative(at).generic_string());
            }
        }
        return out;
    }

    [[nodiscard]] bool gone(const PruneReport& r, const std::filesystem::path& at) {
        return std::ranges::contains(r.emptied, at) &&
               !std::filesystem::exists(std::filesystem::symlink_status(at)) &&
               !git.git(root, {"worktree", "list"}).contains(at.filename().string());
    }
};

// What a tool leaves in a worktree: `make` fills one with it.
struct Kinds : Trash {
    using Make = std::function<void(const std::filesystem::path&)>;

    // What `make` left there goes, all of it.
    void goes(const Make& make) {
        const auto wt = worktree("goes");
        make(wt);
        const auto at = trash(wt);
        const auto r = prune({.now = next_day});
        INFO(kept_why(r, at));
        CHECK(gone(r, at));
    }

    // With `change` made to it the worktree is not even moved: the file `why` (or one in there)
    // keeps it.
    void
    stays(const std::string& name, const Make& make, const Make& change, const std::string& why) {
        INFO(name);
        const auto wt = worktree(name);
        make(wt);
        change(wt);
        land(wt);
        const auto before = files(wt);
        const auto r = prune({.now = moved});
        INFO(kept_why(r, wt));
        CHECK(kept_why(r, wt).starts_with("ignored " + why));
        CHECK(files(wt) == before);
        // Each prune looks at every worktree there is: with the kept ones left, the eighteenth of a
        // case was the eighteenth time for the first.
        git.git(root, {"worktree", "remove", "--force", wt.string()});
    }
};

} // namespace lol::app::test
