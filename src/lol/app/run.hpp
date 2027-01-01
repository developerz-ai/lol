#pragma once

#include "lol/app/error.hpp"
#include "lol/cli.hpp"

#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>

namespace lol::app {

// `lol -p` (and `--json`): one judged run, the report on stdout (or the contracts § 6 events),
// the exit code of contracts § 13: 0 done, 1 stopped, 2 setup, 3 budget, 4 needs input. `link`:
// where its second window is (LOL_LINK, app/link.hpp); empty without one.
[[nodiscard]] int run_headless(const cli::Run& run,
                               const std::filesystem::path& cwd,
                               const std::filesystem::path& link);

// A command line that is none, or a start that failed before there was a run: `why` on stderr and,
// for a run with --json, its `done` event on stdout. Returns its exit code.
[[nodiscard]] int refuse(const Error& why, bool json);

// `lol` with no -p: the REPL. `link`: the same.
[[nodiscard]] int
run_repl(const cli::Run& run, const std::filesystem::path& cwd, const std::filesystem::path& link);

// `lol models [profile]`: every configured provider's models, one `provider/model` per line.
[[nodiscard]] int run_models(const cli::Models& models);

// `lol use [profile]`: the profile new sessions start on (app/profiles.hpp).
[[nodiscard]] int run_use(const cli::Use& use);

// `lol update [--pre]`: install the newest signed release over this binary.
[[nodiscard]] int run_update(const cli::Update& update);

// The REPL banner's line about a newer release, which it installs first where it may
// (app/new_release.hpp): GitHub is asked once a day, LOL_NO_UPDATE_CHECK turns all of it off.
// Blocking until that is done or `stop` is requested, which cancels the request or the update in
// flight; never an error the user sees.
[[nodiscard]] std::optional<std::string> update_line(const std::stop_token& stop);

// `lol bug [text]`: a report for an issue (docs/idea/01-cli.md § Bug reports). `cwd` is empty when
// it cannot be read.
[[nodiscard]] int run_bug(const cli::Bug& bug, const std::filesystem::path& cwd);

// `lol init [url]`. `goes_on`: lol started it by itself, and starts once it is done.
[[nodiscard]] int run_init_command(const cli::Init& init, bool goes_on = false);

// Before the first REPL there ever was: with no config.toml and no key in the environment, `lol
// init`, here and now. What lol exits with when that was called off; nullopt: go on.
[[nodiscard]] std::optional<int> set_up_first();

} // namespace lol::app
