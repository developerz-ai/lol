#pragma once

#include "lol/agent/imports.hpp"
#include "lol/agent/ports.hpp"
#include "lol/prompt/library.hpp"
#include "lol/tools/skill.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

// What a typed line means (docs/idea/04): a plain goal, one of lol's commands, a repo command,
// or housekeeping. The REPL's own commands (/model, /resume, /undo, …) come back as `unknown`.
namespace lol::agent {

struct Invocation {
    enum class Kind { goal, feature, planx, init, compact, autocompact, repo, skill, unknown };

    Kind kind = Kind::goal;
    std::string name; // without the slash
    std::string args;
};

// A built-in wins over a repo command, which wins over a skill of the same name.
[[nodiscard]] Invocation parse_input(std::string_view line,
                                     const imports::CommandCatalog& catalog,
                                     const tools::SkillSource* skills = nullptr);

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
