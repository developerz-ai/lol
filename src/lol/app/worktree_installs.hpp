#pragma once

#include "lol/config/env.hpp"

#include <sys/stat.h>

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Two of Evidence's rules (worktree_evidence.hpp), the ones that look a file's bytes up: what Bun
// installed, by the copy in Bun's cache, and what is in a Python environment, by the hashes its
// packages came with. docs/idea/06-worktrees-and-queues.md § What can be made again. Theirs alone.
namespace lol::app::worktrees {

// `p` itself, not what a link points to.
[[nodiscard]] inline std::optional<struct stat> look(const std::filesystem::path& p) {
    struct stat st{};
    return ::lstat(p.c_str(), &st) == 0 ? std::optional{st} : std::nullopt;
}

[[nodiscard]] inline bool no_newer(const timespec& a, const timespec& b) {
    return std::pair{a.tv_sec, a.tv_nsec} <= std::pair{b.tv_sec, b.tv_nsec};
}

// The bytes of files. With `later` set none is read: a file of the right size counts, and `owed`
// says that some did, so all must be asked again without it.
struct Bytes {
    std::stop_token stop{}; // ends a read: the file has no evidence then
    bool later = false;
    bool owed = false;

    // Do those of `file` have this SHA-256, in the base64 of a wheel's RECORD?
    [[nodiscard]] bool hashed(const std::filesystem::path& file, std::string_view sha256);
    [[nodiscard]] bool same(const std::filesystem::path& a, const std::filesystem::path& b);
};

// `pkg/__pycache__/a.cpython-315.pyc` was compiled from `pkg/a.py`; nullopt = no such name.
[[nodiscard]] std::optional<std::filesystem::path>
compiled_from(const std::filesystem::path& compiled);

// ---- Bun ---------------------------------------------------------------------------------------

// Bun's global cache, as Bun itself looks for it, but for a bunfig.toml.
[[nodiscard]] std::optional<std::filesystem::path> bun_cache(const config::EnvLookup& env);

// What Bun installed by one bun.lock.
class BunInstall {
public:
    // `top`: the directory the lock is in. `lock`: its text, as committed.
    BunInstall(std::filesystem::path top, std::string_view lock, std::filesystem::path cache);

    // Did Bun put the file or link `in` into the node_modules at `modules` (relative to `top`), and
    // has nobody written to it since?
    [[nodiscard]] bool
    made(const std::filesystem::path& modules, const std::filesystem::path& in, Bytes& bytes);

private:
    // One version of a package in the cache. Bun unpacks into a new directory, moves that to its
    // place and only then makes the link its index has of it: what was last written in between is
    // as it was unpacked.
    struct Unpacked {
        std::filesystem::path dir;
        timespec began;
        timespec ended;
    };

    [[nodiscard]] std::vector<Unpacked>& unpacked(const std::string& package);
    [[nodiscard]] bool made_link(const std::filesystem::path& rel,
                                 const std::string& package,
                                 const std::filesystem::path& inside) const;

    std::filesystem::path top_;
    std::filesystem::path cache_;
    // The name in node_modules, and the packages the lock installs there (`lp`: `left-pad`).
    std::map<std::string, std::set<std::string>, std::less<>> packages_;
    // The name in `.bin/`, and the files in their packages the lock has for it.
    std::map<std::string, std::set<std::string>, std::less<>> commands_;
    std::map<std::string, std::string, std::less<>> workspaces_; // by directory: its name
    std::map<std::string, std::vector<Unpacked>> unpacked_;      // asked of the cache once
};

// ---- Python ------------------------------------------------------------------------------------

// The names in a lockfile or a list of requirements, each as pip compares them.
void add_package_names(std::string_view text, std::unordered_set<std::string>& names);

// One virtual environment.
class Venv {
public:
    struct Place {
        std::filesystem::path tree; // the worktree, as it is now
        std::filesystem::path was;  // where it was when the environment was made
        std::filesystem::path main; // the main checkout
        std::filesystem::path rel;  // the environment, in each of them
    };

    // `committed`: is this file in the commit? `named`: the packages the commit names.
    Venv(Place at,
         const std::function<bool(const std::filesystem::path&)>& committed,
         const std::unordered_set<std::string>& named);

    // Did the environment's tools make `inside`, and has nobody written to it since?
    [[nodiscard]] bool made(const std::filesystem::path& inside, Bytes& bytes) const;

private:
    // What a package's RECORD says of one of its files.
    struct Recorded {
        std::string sha256; // "" = of a package the next install may not bring
        std::uintmax_t size = 0;
    };

    void add(const std::filesystem::path& info, bool again);
    [[nodiscard]] bool config_made() const;
    [[nodiscard]] bool as_in_main(const std::filesystem::path& inside) const;
    // `text`, or a line of it, as it would be in the main checkout's environment.
    [[nodiscard]] std::vector<std::string> in_main(std::string text) const;

    Place at_;
    std::unordered_map<std::string, Recorded> recorded_;
    std::set<std::filesystem::path> records_; // the RECORD files themselves
};

} // namespace lol::app::worktrees
