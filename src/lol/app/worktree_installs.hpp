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
#include <utility>
#include <vector>

// Two of Evidence's rules (worktree_evidence.hpp), the ones that know what would be written there
// again, byte for byte: Bun by its lockfile and its cache, a Python environment by the versions in
// the commit and the hashes its packages came with. What they cannot show stays.
// docs/idea/06-worktrees-and-queues.md § What can be made again. Theirs alone.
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

// What Bun puts where for one bun.lock, in its hoisted layout: the lock's own keys say it.
class BunInstall {
public:
    // `top`: the directory the lock is in. `lock`: its text, as committed.
    BunInstall(std::filesystem::path top, std::string_view lock, std::filesystem::path cache);

    // Would Bun write the file or link `rel` (relative to `top`) again just as it is?
    [[nodiscard]] bool made(const std::filesystem::path& rel, Bytes& bytes);

private:
    // One version of a package in the cache. Bun unpacks into a new directory, moves that to its
    // place and only then makes the link its index has of it: what was last written in between is
    // as it was unpacked.
    struct Unpacked {
        std::filesystem::path dir;
        timespec began;
        timespec ended;

        // Its file `inside`, as it was unpacked; nullopt = there is none, or somebody wrote to it.
        [[nodiscard]] std::optional<struct stat> file(const std::filesystem::path& inside) const;
    };

    struct Package {
        std::string name; // in the registry
        std::string version;
        std::optional<std::optional<Unpacked>> from{}; // asked of the cache once
    };

    [[nodiscard]] const std::optional<Unpacked>& unpacked(Package& package) const;

    std::filesystem::path top_;
    std::filesystem::path cache_;
    std::map<std::string, Package, std::less<>> packages_;  // by the directory each is put into
    std::map<std::string, std::string, std::less<>> links_; // to what; "" = the lock leaves it open
};

// ---- Python ------------------------------------------------------------------------------------

// The version of each package an install brings, by its name as pip compares them; "" = the file
// has several. Of a list of requirements only the lines that are a name, `==` and a version.
using Pins = std::map<std::string, std::string, std::less<>>;
[[nodiscard]] Pins pins_of_uv_lock(std::string_view text);
[[nodiscard]] Pins pins_of_requirements(std::string_view text);

// Does the file at `p` start as Python starts what it compiles? The time it was last written and
// the size of its source, as it says there; nullopt = no.
struct CompiledFrom {
    std::uint32_t written = 0;
    std::uint32_t size = 0;
};

[[nodiscard]] std::optional<CompiledFrom> compiled_header(const std::filesystem::path& p);

// One virtual environment.
class Venv {
public:
    struct Place {
        std::filesystem::path tree; // the worktree, as it is now
        std::filesystem::path was;  // where it was when the environment was made
        std::filesystem::path main; // the main checkout
        std::filesystem::path rel;  // the environment, in each of them
    };

    Venv(Place at, const Pins& pins);

    // Would an install write `inside` again just as it is?
    [[nodiscard]] bool made(const std::filesystem::path& inside, Bytes& bytes) const;

private:
    // What a package's RECORD says of one of its files.
    struct Recorded {
        std::string sha256; // "" = of a package no install is known to bring
        std::uintmax_t size = 0;
    };

    void add(const std::filesystem::path& info, bool again);
    // Has the main checkout's environment the same, but for the path of either and for versions?
    [[nodiscard]] bool as_in_main(const std::filesystem::path& inside) const;

    // What went first is gone in the trash, and was looked at before the move.
    [[nodiscard]] bool in_trash() const { return at_.was != at_.tree; }

    Place at_;
    std::unordered_map<std::string, Recorded> recorded_;
    std::set<std::filesystem::path> records_; // the RECORD files themselves
};

} // namespace lol::app::worktrees
