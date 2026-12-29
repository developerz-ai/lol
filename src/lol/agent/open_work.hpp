#pragma once

#include "lol/agent/ports.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// What is not committed in a checkout: the names by `git status`, the content by `git hash-object`,
// on the shell's pool, never on the agent's strand.
namespace lol::agent {

// Lockless, as lol's shell starts git. It names no file that was only touched.
inline constexpr std::string_view kGitStatus = "git status --porcelain -z --untracked-files=all";

// One file of it, `XY path\0`: how it is staged, how it differs from that, and the raw path from
// the checkout's top. ' ' = not at all, '?' = untracked.
struct Uncommitted {
    char staged = ' ';
    char open = ' ';
    std::string_view path{};
};

// Without the last record when the output was cut inside it.
[[nodiscard]] std::vector<Uncommitted> uncommitted_in(std::string_view status);

// What one look may take, all the submodules in it together.
struct LookBudget {
    std::uintmax_t bytes = std::numeric_limits<std::uintmax_t>::max(); // of files, to read
    std::chrono::steady_clock::time_point until = std::chrono::steady_clock::time_point::max();

    [[nodiscard]] bool late() const { return std::chrono::steady_clock::now() > until; }
};

struct SubmoduleWork {
    std::string path{};     // from the top of the checkout it is in
    std::uint64_t hash = 0; // of its commit and of all that is not committed in it
    std::string commit{};   // the start of its id; empty: git does not say what is in it
    std::string open{};     // what is not committed: `a.txt, new file b.txt and 2 more`
    bool whole = true;      // as OpenWork::whole
};

struct OpenWork {
    std::uint64_t hash = 0;
    std::vector<SubmoduleWork> submodules{};
    // false: some of it is in no hash, since git printed more than lol reads, or the budget was
    // spent.
    bool whole = true;
};

// These files as they are now, by name and content. A link is its target's name, never followed; a
// submodule its commit and what is open in it, its own submodules too; anything else (a socket, a
// file that is gone) its name alone. `open` views into the caller's text.
[[nodiscard]] boost::asio::awaitable<OpenWork> open_work(Shell& shell,
                                                         std::vector<Uncommitted> open,
                                                         std::filesystem::path top,
                                                         LookBudget& budget);

// The same of all that is not committed in the submodule at `top`.
[[nodiscard]] boost::asio::awaitable<SubmoduleWork>
submodule_work(Shell& shell, std::filesystem::path top, LookBudget& budget);

// Shell commands that print the blob id of each path, in order, run from the checkout's top:
// `printf '%s\n' … | git hash-object --stdin-paths`, each at most kHashBatch bytes long; a path
// that git would not read there as it is written (a line break in it, a `"` in front) gets a
// `git hash-object -- '<path>'` of its own. Run on the shell's blocking pool, never the agent's
// strand.
inline constexpr std::size_t kHashBatch = std::size_t{128} * 1024;

struct HashBatch {
    std::string command;
    std::span<const std::string_view> paths; // what it hashes, in order: views into the caller's
};

[[nodiscard]] std::vector<HashBatch> hash_object_batches(std::span<const std::string_view> paths);

} // namespace lol::agent
