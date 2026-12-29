#pragma once

#include "lol/app/command.hpp"
#include "lol/app/worktree.hpp"
#include "lol/app/worktree_installs.hpp"
#include "lol/tools/fs.hpp"

#include <sys/stat.h>

#include <array>
#include <cstdint>
#include <ctime>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Which files of a merged worktree are no only copy: asked before it is moved to the trash
// (worktree_prune.cpp) and again as it is emptied there (worktree_trash.cpp).
// docs/idea/06-worktrees-and-queues.md § Removal has the rules. Theirs alone.
namespace lol::app::worktrees {

// The directory `rel` ("" = that one itself) below the one `top` is open on, reached through no
// link, no `..` and no mount point: what is mounted there, a bind mount too, is not the worktree's.
// Empty when there is none, or the kernel cannot tell (openat2: Linux 5.6).
[[nodiscard]] tools::UniqueFd open_below(int top, const std::filesystem::path& rel);

// Calls `visit` with every file under the directory `rel` of `tree` (relative to `tree`; "" = all
// of it, but its own `.git`) until it returns false: a directory's own files before those of the
// directories in it. A link is a file, never followed. What is not looked into is one path that
// ends in '/': a directory that open_below does not open, and a git repository of its own. Returns
// the directories it did look into, each before those in it.
std::vector<std::filesystem::path>
each_file(const std::filesystem::path& tree,
          const std::filesystem::path& rel,
          const std::function<bool(const std::filesystem::path&)>& visit);

// The files and links of a commit, by path, each with its git object.
using Committed = std::unordered_map<std::string, std::string>;
[[nodiscard]] std::expected<Committed, std::string>
files_of(const std::filesystem::path& tree, const std::string& commit, const RunCommand& run);

// Which files of one worktree that git does not hold are no only copy. Each kind of tool has a rule
// (kRules): what it looks at is what the tool itself left behind, never a directory's name alone
// (`Testing/notes.txt` may be someone's), and it answers for one file, not for a directory.
class Evidence {
public:
    // `committed`: the files of the commit the worktree's branch holds. `options` has the
    // environment Bun's cache is found by, and the stop that ends a read.
    Evidence(std::filesystem::path tree,
             std::filesystem::path repo_root,
             Committed committed,
             const PruneOptions& options,
             RunCommand run)
        : tree_(std::move(tree))
        , repo_root_(std::move(repo_root))
        , committed_(std::move(committed))
        , env_(options.env)
        , run_(std::move(run))
        , bytes_{.stop = options.stop} {}

    // Is there evidence that a build, an install or a run makes the file `rel` again and that
    // nobody wrote to it since? Or that the main checkout has it too: the top-level `.env*` lol -w
    // copied in, the same bytes in a regular file. Any other `.env*`, and what the guards kept in
    // `tmp/lol/kept/`, never.
    [[nodiscard]] bool again(const std::filesystem::path& rel);

    // Asks first for all that reads no file whole: until read_owed(), one that has the size it
    // should have is taken to have the bytes, too.
    void read_later() { bytes_.later = true; }

    // From here on bytes are read. False: none were owed, every answer so far stands.
    [[nodiscard]] bool read_owed() {
        bytes_.later = false;
        return std::exchange(bytes_.owed, false);
    }

    // How late `rel` goes, one the rules know: 0 = in its turn, else after all the files that a
    // rule reads it to answer for, in this order.
    [[nodiscard]] static int proves(const std::filesystem::path& rel);

    [[nodiscard]] const Committed& committed() const { return committed_; }

private:
    // A file in a directory with a tool's name.
    struct Place {
        std::filesystem::path dir;   // that directory, relative to the worktree
        std::vector<std::string> in; // the file below it, name by name

        [[nodiscard]] std::string inside() const;
    };

    // One tool: the name of its directory, and whether it made a file in there.
    struct Rule {
        std::string_view dir;
        bool (Evidence::*made)(const Place&);
    };

    static const std::array<Rule, 9> kRules;

    // Each output, relative to the build tree, and when at the latest its own command wrote it, in
    // nanoseconds since the epoch.
    using NinjaLog = std::unordered_map<std::string, std::int64_t>;

    // The first install into a node_modules: from when it was made to when it was filled.
    struct Install {
        timespec began;
        timespec ended;
    };

    // One compile, or one run of a build script, as Cargo's fingerprint tells of it.
    struct CargoUnit {
        std::vector<std::string> names; // `lib-serde`, `run-build-script-build-script-build`
        std::optional<timespec> began;
        std::optional<timespec> ended;

        [[nodiscard]] bool wrote(const struct stat& st) const;
    };

    // One `target/<profile>/`.
    struct CargoProfile {
        std::map<std::string, CargoUnit, std::less<>> units;       // by their 16-digit hash
        std::optional<std::set<std::pair<dev_t, ino_t>>> linked{}; // the units' files by inode
    };

    [[nodiscard]] bool by_ninja(const std::filesystem::path& rel);
    [[nodiscard]] bool by_installer(const Place& at);
    [[nodiscard]] bool by_bun(const Place& at);
    [[nodiscard]] bool by_venv(const std::filesystem::path& rel);
    [[nodiscard]] bool by_cargo(const Place& at);
    [[nodiscard]] bool by_yarn(const Place& at);
    [[nodiscard]] bool by_vitest(const Place& at);
    [[nodiscard]] bool by_python(const Place& at);
    [[nodiscard]] bool by_pytest(const Place& at);
    [[nodiscard]] bool by_mypy(const Place& at);
    [[nodiscard]] bool by_ruff(const Place& at);

    // The text of a file as the commit has it; nullopt = it has none, or git cannot say.
    [[nodiscard]] std::optional<std::string> committed_text(const std::string& rel) const;
    // The packages that the lockfiles and the requirements in the commit name.
    [[nodiscard]] const std::unordered_set<std::string>& named_packages();
    [[nodiscard]] bool is_ninja_tree(const std::filesystem::path& dir);
    [[nodiscard]] const NinjaLog& ninja_log(const std::filesystem::path& dir);
    // Does `dir` hold the cache tag this tool writes? "" = one that names no tool.
    [[nodiscard]] bool tagged(const std::filesystem::path& dir, std::string_view tool);
    // The one into `dir`, or into the node_modules of a directory above it.
    [[nodiscard]] std::optional<Install> installed(const std::filesystem::path& dir);
    [[nodiscard]] bool untouched(const std::filesystem::path& package, const Install& by);
    [[nodiscard]] CargoProfile& cargo_profile(const std::filesystem::path& dir);
    [[nodiscard]] bool cargo_unit_made(const std::filesystem::path& profile,
                                       const std::vector<std::string>& in);
    [[nodiscard]] bool cargo_final(const std::filesystem::path& profile, const std::string& name);

    std::filesystem::path tree_;
    std::filesystem::path repo_root_;
    Committed committed_;
    config::EnvLookup env_;
    RunCommand run_;
    Bytes bytes_;
    // Each asked of the disk once, before the first file that needs it goes.
    std::map<std::filesystem::path, bool> ninja_trees_;
    std::map<std::filesystem::path, NinjaLog> ninja_logs_;
    std::map<std::filesystem::path, std::optional<Install>> installs_;
    std::map<std::filesystem::path, bool> packages_;
    std::map<std::filesystem::path, std::string> tags_;
    std::map<std::filesystem::path, CargoProfile> cargo_;
    std::map<std::filesystem::path, std::optional<BunInstall>> bun_;
    std::map<std::filesystem::path, std::optional<Venv>> venvs_;
    std::optional<std::unordered_set<std::string>> named_{};
};

} // namespace lol::app::worktrees
