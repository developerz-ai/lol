#pragma once

#include "lol/cli.hpp"

#include <filesystem>

namespace lol::app {

// `lol -p` (and `--json`): one judged run, the report on stdout (or the contracts § 6 events),
// the exit code of contracts § 13: 0 done, 1 stopped, 2 setup, 3 budget.
[[nodiscard]] int run_headless(const cli::Run& run, const std::filesystem::path& cwd);

// `lol` with no -p: the REPL.
[[nodiscard]] int run_repl(const cli::Run& run, const std::filesystem::path& cwd);

// `lol models [profile]`: every configured provider's models, one `provider/model` per line.
[[nodiscard]] int run_models(const cli::Models& models);

// `lol init`.
[[nodiscard]] int run_init_command();

} // namespace lol::app
