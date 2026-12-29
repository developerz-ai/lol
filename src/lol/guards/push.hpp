#pragma once

// What a `git push` sends, and where: by its words, and by what the configuration makes of them (as
// git's own builtin/push.c). Internal to src/lol/guards.

#include "lol/guards/shell.hpp"

#include <filesystem>
#include <string>
#include <string_view>

namespace lol::guards {

struct Push {
    bool forces = false;  // -f, --force, --force-with-lease, --mirror
    bool deletes = false; // -d, --delete: every ref it names goes
    bool prunes = false;  // --prune, --mirror: so does what a pattern fits and the clone has not
    bool dry = false;     // -n, --dry-run
    std::string remote{}; // as the line names it
    Words specs{};        // `x`, `HEAD:x`, `refs/heads/*` for --all; none: the current branch
    Words has{}; // what is there already, as revisions: the branches the clone knows of that remote

    // May the configuration send it elsewhere? It names nothing, or something without a `:`.
    [[nodiscard]] bool by_name() const;
};

// `git push <args>`.
[[nodiscard]] Push read_push(const Words& args);

// `push`, run in `dir`, as the rows of kPushConfig have it.
[[nodiscard]] Push
as_configured(Push push, std::string_view rows, const std::filesystem::path& dir);

// The commits it sends, as revisions; none for one that sends no commit.
[[nodiscard]] Words pushed_revs(const Push& push);

// Why a push in `dir` must not run: it rewrites or deletes the default branch, by the branch of the
// checkout there, or of `otherwise` where that is none. Empty: it may.
[[nodiscard]] std::string push_refusal(const Push& push,
                                       const std::filesystem::path& dir,
                                       const std::filesystem::path& otherwise = {});

// Why it must not force or delete what `filler`, an `xargs`, adds to its words, or puts into them.
// Empty: it does neither.
[[nodiscard]] std::string unseen_refusal(const Push& push, std::string_view filler);

} // namespace lol::guards
