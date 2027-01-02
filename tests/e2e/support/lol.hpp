#pragma once

#include "child.hpp"
#include "temp_dir.hpp"

#include <chrono>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace lol::e2e {

// The terminal LolWorld::start() gives lol.
inline constexpr int kTerminalRows = 30;
inline constexpr int kTerminalCols = 160;

// The lol binary under test, from the LOL_E2E_BINARY compile definition.
[[nodiscard]] std::filesystem::path lol_binary();

// A sealed world for one lol run: its own HOME (so ~/.lol/lol.db, config, logs and caches are
// fresh and removed afterwards), the fake provider as the only provider (the env profile,
// 02-providers § Config), no update check, a fixed git identity, nothing else from the
// developer's environment.
class LolWorld {
public:
    explicit LolWorld(std::string provider_base_url);

    [[nodiscard]] const std::filesystem::path& home() const { return home_.path(); }

    [[nodiscard]] std::vector<std::string> env(bool terminal = false) const;

    // A KEY=value for every later run in this world; replaces an earlier value of KEY.
    void set(std::string key_value) { extra_.push_back(std::move(key_value)); }

    // `bin` before the rest of the PATH for every later run: the test's own gh, git or heavy.
    void path_first(const std::filesystem::path& bin);

    // Every later run is of a lol of this world's own, at the path this gives: a test can put
    // another file in its place, as an update does.
    [[nodiscard]] std::filesystem::path own_binary();

    // `lol args...` in `cwd`, stdin fed from `stdin_data`, to completion or `timeout`.
    [[nodiscard]] std::expected<Captured, std::string>
    run(const std::filesystem::path& cwd,
        std::vector<std::string> args,
        std::string stdin_data = {},
        std::chrono::milliseconds timeout = std::chrono::seconds{90}) const;

    // `lol args...` left running (pipe or pty), for REPL and kill tests.
    [[nodiscard]] std::expected<Child, std::string> start(const std::filesystem::path& cwd,
                                                          std::vector<std::string> args,
                                                          bool pty,
                                                          int cols = kTerminalCols) const;

private:
    TempDir home_;
    std::string base_url_;
    std::vector<std::string> extra_;
    std::optional<TempDir> own_;
    std::filesystem::path exe_ = lol_binary();
};

// Leaves a REPL on a pty: types /exit until lol is gone, since the editor drops what was typed
// before it took the terminal back from a command. Empty when it is still there after a minute.
[[nodiscard]] std::optional<Exit> quit(Child& repl);

// "exit N" + both streams + the end of the log, for assertion messages.
[[nodiscard]] std::string show(const Captured& c);

} // namespace lol::e2e
