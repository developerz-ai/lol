#pragma once

#include "lol/agent/imports.hpp"
#include "lol/agent/ports.hpp"
#include "lol/prompt/library.hpp"
#include "lol/tools/skill.hpp"

#include <boost/asio/awaitable.hpp>

#include <array>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// What a typed line means (docs/idea/04): a plain goal, one of lol's commands, a repo command,
// or housekeeping, which the REPL answers itself: no prompt, and never sent to a model.
namespace lol::agent {

// The commands that start a run.
inline constexpr std::array<std::string_view, 4> kRunCommands{"goal", "feature", "planx", "init"};
inline constexpr std::array<std::string_view, 11> kHousekeeping{"autocompact",
                                                                "bug",
                                                                "clear",
                                                                "compact",
                                                                "effort",
                                                                "exit",
                                                                "mcp",
                                                                "model",
                                                                "resume",
                                                                "status",
                                                                "usage"};

// `text` with each `@path` at a word start followed by that file's content in <file> blocks at
// the end (capped per file and in total). Paths are relative to `root`; one that is no file stays
// a plain word, one outside `root` is named as not included. A `<stdin>` block is data and is not
// searched.
[[nodiscard]] std::expected<std::string, std::string>
attach_files(std::string_view text, const std::filesystem::path& root);

struct Invocation {
    enum class Kind { goal, feature, planx, init, housekeeping, repo, skill, unknown };

    Kind kind = Kind::goal;
    std::string name; // without the slash
    std::string args;
};

// A built-in wins over a repo command, which wins over a skill of the same name.
[[nodiscard]] Invocation parse_input(std::string_view line,
                                     const imports::CommandCatalog& catalog,
                                     const tools::SkillSource* skills = nullptr);

// One single-quoted shell word, so `arg` is data, never shell source.
[[nodiscard]] std::string shell_quote(std::string_view arg);

// A prompt-bearing invocation, ready to run.
struct Prepared {
    std::string prompt;
    std::string goal; // what the judge holds the run to
    bool judged = false;
    std::string model; // a repo command's `model:`; empty = staff default
};

// goal / feature / planx / init / repo / skill. A repo `feature`, `planx` or `init` overrides the
// built-in and gets lol's footer.
[[nodiscard]] boost::asio::awaitable<std::expected<Prepared, std::string>>
prepare(const Invocation& inv,
        const prompt::Library& library,
        const imports::CommandCatalog& catalog,
        Shell& shell,
        std::filesystem::path root,
        std::string_view scratch_dir,
        std::string_view scratchpad,
        const tools::SkillSource* skills = nullptr);

// Shell-like split: whitespace separates, quotes group, backslash escapes.
[[nodiscard]] std::vector<std::string> split_args(std::string_view args);

// A command file's body with `$ARGUMENTS`/`$1…$9` (markdown) or `{{args}}` (Gemini toml)
// filled, `` !`cmd` `` / `!{cmd}` replaced by the command's output, and `@path` / `@{path}`
// replaced by the file (capped per file and per command). Spans, placeholders and references
// come from the template only: the arguments are data (shell-quoted inside a command) and a
// command's output is never scanned again.
[[nodiscard]] boost::asio::awaitable<std::expected<std::string, std::string>>
expand_command(const imports::CommandDef& def,
               std::string_view args,
               Shell& shell,
               std::filesystem::path root);

} // namespace lol::agent
