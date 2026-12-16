#pragma once

#include "lol/app/session.hpp"

#include "lol.hpp"

#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace lol::e2e {

// The whole process environment becomes a LolWorld's, and is put back on destruction: a Session
// opened in the test process must not see the developer's HOME, keys or PATH extras. Made before
// any Session (setenv is not thread safe).
class SealedEnv {
public:
    explicit SealedEnv(const LolWorld& world);
    ~SealedEnv();
    SealedEnv(const SealedEnv&) = delete;
    SealedEnv& operator=(const SealedEnv&) = delete;
    SealedEnv(SealedEnv&&) = delete;
    SealedEnv& operator=(SealedEnv&&) = delete;

private:
    std::vector<std::string> old_;
};

// The app's composition root in this process, as the REPL opens it: for what only its callers see
// (Esc, /undo, a wake between runs). Fails the test when it does not open.
[[nodiscard]] std::unique_ptr<app::Session>
open_session(const std::filesystem::path& cwd, agent::Observer* ui = nullptr, cli::Run run = {});

} // namespace lol::e2e
