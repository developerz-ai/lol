#include "lol.hpp"

#include "fixture_repo.hpp"

#include <algorithm>
#include <cstddef>
#include <format>
#include <fstream>
#include <iterator>
#include <utility>

#ifndef LOL_E2E_BINARY
#error "LOL_E2E_BINARY must name the lol binary (set by CMake)"
#endif

namespace lol::e2e {

std::filesystem::path lol_binary() {
    return LOL_E2E_BINARY;
}

LolWorld::LolWorld(std::string provider_base_url)
    : home_("home"), base_url_(std::move(provider_base_url)) {
}

std::vector<std::string> LolWorld::env(bool terminal) const {
    auto env = git_env(home());
    env.push_back(std::format("XDG_CACHE_HOME={}", (home() / ".cache").string()));
    env.push_back(std::format("XDG_CONFIG_HOME={}", (home() / ".config").string()));
    env.push_back(std::format("TMPDIR={}", home().string()));
    env.push_back(std::format("ANTHROPIC_BASE_URL={}", base_url_));
    env.push_back("ANTHROPIC_API_KEY=e2e-not-a-real-key");
    env.push_back("LOL_NO_UPDATE_CHECK=1");
    // Hermetic: anything that is not the fake provider (models.dev, web fetches) goes to a
    // dead proxy and fails fast instead of touching the internet.
    env.push_back("HTTPS_PROXY=http://127.0.0.1:9");
    env.push_back("HTTP_PROXY=http://127.0.0.1:9");
    env.push_back("NO_PROXY=127.0.0.1,localhost");
    // Nobody sits here: else a sign-in opens the browser of whoever runs the tests, on a Mac always
    // (open_in_browser).
    env.push_back("SSH_CONNECTION=192.0.2.1 5 192.0.2.2 22");
    env.push_back(terminal ? "TERM=xterm-256color" : "TERM=dumb");
    env.push_back("NO_COLOR=1");
    for (const auto& kv : extra_) {
        const auto key = kv.substr(0, kv.find('=') + 1);
        std::erase_if(env, [&](const std::string& e) { return e.starts_with(key); });
        env.push_back(kv);
    }
    return env;
}

void LolWorld::path_first(const std::filesystem::path& bin) {
    set(std::format("PATH={}:{}", bin.string(), hermetic_path()));
}

std::filesystem::path LolWorld::own_binary() {
    own_.emplace("bin", lol_binary().parent_path()); // beside it: a hard link costs no copy
    exe_ = own_->path() / "lol";
    std::filesystem::create_hard_link(lol_binary(), exe_);
    return exe_;
}

std::expected<Captured, std::string> LolWorld::run(const std::filesystem::path& cwd,
                                                   std::vector<std::string> args,
                                                   std::string stdin_data,
                                                   std::chrono::milliseconds timeout) const {
    args.insert(args.begin(), exe_.string());
    auto child = Child::spawn(SpawnOptions{.argv = std::move(args),
                                           .cwd = cwd,
                                           .env = env(),
                                           .stdin_data = std::move(stdin_data),
                                           .pty = false,
                                           .pty_cols = 100,
                                           .pty_rows = 30});
    if (!child) {
        return std::unexpected(child.error());
    }
    const auto exit = child->wait(timeout);
    if (!exit) {
        return std::unexpected(std::format("lol timed out after {} s\nstdout:\n{}\nstderr:\n{}",
                                           timeout.count() / 1000,
                                           child->out(),
                                           child->err()));
    }
    std::ifstream file(home() / ".lol" / "logs" / "lol.log");
    std::string log{std::istreambuf_iterator<char>(file), {}};
    constexpr std::size_t kEnd = 4000;
    log.erase(0, log.size() - std::min(log.size(), kEnd));
    return Captured{.exit = *exit, .out = child->out(), .err = child->err(), .log = std::move(log)};
}

std::expected<Child, std::string> LolWorld::start(const std::filesystem::path& cwd,
                                                  std::vector<std::string> args,
                                                  bool pty,
                                                  int cols) const {
    args.insert(args.begin(), exe_.string());
    // Wide enough for a line that names the repo, however long the TMPDIR it is in: a wrapped line
    // hides the text a case waits for.
    return Child::spawn(SpawnOptions{.argv = std::move(args),
                                     .cwd = cwd,
                                     .env = env(pty),
                                     .stdin_data = {},
                                     .pty = pty,
                                     .pty_cols = cols,
                                     .pty_rows = kTerminalRows});
}

std::optional<Exit> quit(Child& repl) {
    for (int i = 0; i < 30; ++i) {
        (void)repl.write("/exit\r"); // fails once lol is gone: the wait says so
        if (auto exit = repl.wait(std::chrono::seconds{2})) {
            return exit;
        }
    }
    return std::nullopt;
}

std::string show(const Captured& c) {
    return std::format("exit {} (signal {})\n--- stdout\n{}\n--- stderr\n{}\n--- lol.log\n{}",
                       c.exit.code,
                       c.exit.signal,
                       c.out,
                       c.err,
                       c.log);
}

} // namespace lol::e2e
