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

// What a typed line means (docs/idea/04): a message, one of lol's commands, a repo command, or
// housekeeping, which the REPL answers itself: no prompt, and never sent to a model.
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
// The REPL answers these and `/help` as well, but a repo's own command of that name wins. They are
// what other CLIs call /clear, and take no arguments.
inline constexpr std::array<std::string_view, 2> kClearToo{"new", "reset"};

// `text` with each `@path` at a word start followed by that file's content in <file> blocks at
// the end (capped per file and in total). Paths are relative to `root`; one that is no file stays
// a plain word, one outside `root` is named as not included. A `<stdin>` block is data and is not
// searched.
[[nodiscard]] std::expected<std::string, std::string>
attach_files(std::string_view text, const std::filesystem::path& root);

struct Invocation {
    // `plain`: a line without a command, a message in the conversation (decision 027).
    enum class Kind { plain, goal, feature, planx, init, housekeeping, repo, skill, unknown };

    Kind kind = Kind::plain;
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
    std::string goal; // what the judge holds the run to; of a plain line, the line
    // One of lol's own runs, or a repo's version of one: held until its report. Else a message,
    // whose turn ends when the model ends it (decision 027).
    bool run = false;
    bool judged = false;
    std::string model; // a repo command's `model:`; empty = staff default
};

// How a judged run is done, out of prompts/commands/goal.md without its `## Request`. The run's
// prompt says it once, and a summary takes that away: it is pinned beside the goal (Pins::rules),
// and told to a run taken up again that lost it. The same bytes every time.
[[nodiscard]] std::string run_rules(const prompt::Library& library);

// What the user said in a message of the conversation, without what lol put around it: of the
// prompt of `/goal x` it leaves `/goal x`, of run_rules() nothing.
[[nodiscard]] std::string without_prompts(std::string message, const prompt::Library& library);

// Every kind but housekeeping and unknown. A plain line goes as it was typed, with its files. A
// repo's own `lgoal`, `lfeature`, `lplanx` and `linit` get lol's footer.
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
