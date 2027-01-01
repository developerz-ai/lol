#pragma once

#include "lol/agent/imports.hpp"
#include "lol/agent/ports.hpp"
#include "lol/prompt/library.hpp"
#include "lol/prompt/render.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// System prompt assembly, cached prefix first (docs/idea/03 § Context assembly):
// lol's prompt → environment → project instructions → skill index.
namespace lol::agent {

// Where finished work can go from the checkout. Never the URL: it can hold a credential.
struct Remote {
    std::string name; // origin, else the first there is; empty: there is none
    std::string host; // empty: a repository by path

    // From what `git remote -v` prints.
    [[nodiscard]] static Remote from(std::string_view listing);

    // What the user runs for PRs to work there; empty where no login brings them.
    [[nodiscard]] std::string login() const;
};

struct Environment {
    std::string cwd;
    std::string tree; // 2-level listing
    std::string git;  // branch + status summary, or why there is none
    std::string os;
    std::string date;
    std::string model;
    std::string staff;
    std::string scratchpad{}; // the session's; empty: none (it could not be made)
    std::string user{}; // where the user is, when that changes the rules (`lol -p`); else empty
    std::optional<Remote> remote{}; // nullopt: git did not say, or there is no repository
    std::optional<bool> prs{};      // whether lol can open PRs there; nullopt: nobody asked gh
    // Databases in the checkout when the run began, ignored ones too: the user's data.
    std::vector<std::string> data_files{};

    [[nodiscard]] std::string render() const;
};

inline constexpr std::size_t kTreeEntries = 200;

// Two levels below `dir`, dirs first then files, sorted; VCS and dependency dirs are named but
// not entered. Every top-level name is listed before any below it; the room left is shared
// round-robin among the top-level dirs, so one huge dir cannot hide the others. Past
// `max_entries` the rest is counted, not listed. Read from the filesystem: outside a git repo.
[[nodiscard]] std::string list_tree(const std::filesystem::path& dir,
                                    std::size_t max_entries = kTreeEntries);

// The same tree from repo-relative paths, one per line (`git ls-files` output, cut to three
// levels): what git ignores never shows, nor does an empty dir.
[[nodiscard]] std::string tree_of_paths(std::string_view paths,
                                        std::size_t max_entries = kTreeEntries);

// The one command probe_environment() runs: the branch and counts, the remotes after
// kRemotesMarker, then the tree's paths after kTreeMarker (tracked and untracked files, ignore
// rules honoured).
inline constexpr std::string_view kRemotesMarker = "--- lol remotes ---";
inline constexpr std::string_view kTreeMarker = "--- lol tree ---";

[[nodiscard]] boost::asio::awaitable<Environment>
probe_environment(Shell& shell, std::filesystem::path cwd, std::string model, std::string staff);

// Everything discovered in the repo and the user's home. Discovered again when what it read
// changes: commands at the next line, the rest at the next run (08 § When a change takes effect).
struct ProjectContext {
    imports::Roots roots;
    imports::InstructionSet instructions;
    imports::CommandCatalog commands;
    imports::RoleCatalog roles;
    imports::SkillCatalog skills;
    imports::McpConfig mcp;

    [[nodiscard]] static ProjectContext discover(const imports::Roots& roots,
                                                 const prompt::Library& library);

    // Every file and dir discover() reads, for a tools::FileWatch.
    [[nodiscard]] std::vector<tools::Watched> watched() const;
    // What discover() reads whatever it finds, to stamp before it reads (stamp, then read).
    [[nodiscard]] static std::vector<tools::Watched> watched_before(const imports::Roots& roots);
    // The rest of watched(), which it had to read to know of: mostly files named there already.
    [[nodiscard]] std::vector<tools::Watched> found() const;
};

// The project as it is now, read again when what it read changes (08 § When a change takes
// effect). Stamp, then read: every watch takes its stamps before discovery reads, so an edit made
// during a read is seen at the next look. Commands are their own state: a rediscovery never puts
// back a catalog older than the one now() refreshed.
class LiveProject {
public:
    // `after_read`: called each time discovery has read, before it publishes (a test edits files
    // there, as a user may during the read). `library` outlives the object.
    LiveProject(imports::Roots roots,
                const prompt::Library& library,
                std::function<void()> after_read = {});

    // The project now: its commands read again when their files changed. Any thread.
    [[nodiscard]] std::shared_ptr<const ProjectContext> now();
    // Discovered again when what it read changed since the last look; null = nothing did. One
    // caller at a time (a run's start, a summary during it).
    [[nodiscard]] std::shared_ptr<const ProjectContext> reload();

private:
    imports::Roots roots_;
    const prompt::Library& library_;
    std::function<void()> after_read_;
    tools::FileWatch context_watch_; // reload()'s caller only
    std::mutex mutex_;               // guards project_ and commands_watch_
    std::shared_ptr<const ProjectContext> project_;
    tools::FileWatch commands_watch_;
};

// `claude-opus-5-5` → `claude`, `z-ai/glm-5.4` → `glm`: picks `prompts/models/<family>.md`.
[[nodiscard]] std::string model_family(std::string_view model_id);

[[nodiscard]] std::expected<std::string, prompt::RenderError>
system_prompt(const prompt::Library& library,
              const Environment& env,
              const ProjectContext& project,
              std::string_view scratch_dir);

// The system prompt in two blocks: what stays the same across a resume or a staff change, cached
// on its own, and the environment (date, staff, git, tree) after it.
struct SystemPrompt {
    std::string stable;
    std::string tail; // from `# Environment` on; empty = none
};

// Splits a rendered system prompt at its last `# Environment` heading (prompts/system.md ends
// with that section).
[[nodiscard]] SystemPrompt split_volatile(std::string full);

// What the cached part `now` says otherwise than `then`, for an agent that goes on behind `then`:
// the instruction files with their new text, and of the lists (files to read, skills, roles) the
// lines that came, changed or went.
struct PromptNews {
    std::string text; // empty: nothing to tell
    // lol's own words differ too, as another version's do: that is not told, only sent.
    bool untold = false;
};

[[nodiscard]] PromptNews prompt_news(std::string_view then, std::string_view now);

// The cached part as an agent knows it once it was reminded of an edit. A file whose text the
// reminder did not have is taken out, so prompt_news() tells of it whatever it says then.
[[nodiscard]] std::string prompt_after(std::string_view prompt,
                                       const imports::InstructionEdits::Edit& edit);

} // namespace lol::agent
