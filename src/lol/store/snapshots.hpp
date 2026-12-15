#pragma once

#include "lol/store/error.hpp"
#include "lol/store/paths.hpp"
#include "lol/store/runner.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace lol::store {

// Private git object store for /undo (contracts § 12): ~/.lol/snap/<repo-hash>.git with the repo
// as its work tree. Never touches the repo's own .git. Each snapshot is a tree id stored on the
// message row; a per-session ref (refs/lol/<session>) chains commits over those trees so
// `git gc` keeps them until the session is pruned.
class Snapshots {
public:
    Snapshots(Runner& runner, std::filesystem::path git_dir, std::filesystem::path work_tree);

    [[nodiscard]] static Snapshots
    for_repo(Runner& runner, const Paths& paths, const std::filesystem::path& repo_root);

    // Records the work tree as it is now (honouring .gitignore); returns the tree id.
    [[nodiscard]] Result<std::string> take(std::int64_t session_id);

    // Puts every file that differs between `before` and `after` back to its `before` state:
    // changed and deleted files are restored, files created since are removed. Returns the
    // paths it touched, relative to the work tree.
    [[nodiscard]] Result<std::vector<std::string>> undo(const std::string& before,
                                                        const std::string& after);

    // Drops a session's ref; its trees become garbage for the next gc.
    [[nodiscard]] Result<void> drop_session(std::int64_t session_id);

    // Session ids that still have snapshots.
    [[nodiscard]] Result<std::vector<std::int64_t>> sessions();

    // git gc --prune=now: deletes the objects of dropped sessions.
    [[nodiscard]] Result<void> gc();

    [[nodiscard]] const std::filesystem::path& git_dir() const { return git_dir_; }

private:
    [[nodiscard]] Result<void> ensure_init();
    [[nodiscard]] Result<Output> git(std::vector<std::string> args);
    Runner* runner_;
    std::filesystem::path git_dir_;
    std::filesystem::path work_tree_;
};

} // namespace lol::store
