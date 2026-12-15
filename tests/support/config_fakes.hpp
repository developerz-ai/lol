#pragma once

// Test doubles for src/lol/config: an in-memory environment, a scripted `!command` runner, and a
// scoped change to the real process environment. A temp HOME is tests/support/temp_dir.hpp.

#include "lol/config/env.hpp"
#include "lol/config/error.hpp"
#include "lol/config/keys.hpp"

#include <atomic>
#include <cstdlib>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace lol::config::test {

// An environment that holds exactly the variables a test sets.
class FakeEnv {
public:
    FakeEnv& set(std::string name, std::string value) {
        (*vars_)[std::move(name)] = std::move(value);
        return *this;
    }

    [[nodiscard]] EnvLookup lookup() const {
        return [vars = vars_](std::string_view name) -> std::optional<std::string> {
            const auto it = vars->find(std::string{name});
            if (it == vars->end() || it->second.empty()) {
                return std::nullopt;
            }
            return it->second;
        };
    }

private:
    std::shared_ptr<std::map<std::string, std::string>> vars_ =
        std::make_shared<std::map<std::string, std::string>>();
};

// Answers `!command` keys from a table and counts the runs.
class FakeRunner {
public:
    FakeRunner& on(std::string command, std::string output) {
        state_->outputs[std::move(command)] = std::move(output);
        return *this;
    }

    [[nodiscard]] int runs() const { return state_->runs.load(); }

    [[nodiscard]] CommandRunner runner() const {
        return [state = state_](std::string_view command) -> std::expected<std::string, Error> {
            ++state->runs;
            const auto it = state->outputs.find(std::string{command});
            if (it == state->outputs.end()) {
                return std::unexpected(Error{.code = Code::command_failed,
                                             .message = std::format("`{}` exited 127", command),
                                             .fix = {}});
            }
            return it->second;
        };
    }

private:
    struct State {
        std::map<std::string, std::string> outputs;
        std::atomic<int> runs{0};
    };

    std::shared_ptr<State> state_ = std::make_shared<State>();
};

// Sets a variable in the real process environment, for code that hands `environ` to a child
// (the shell runner); restores the previous value, or unsets it, on scope exit. Only for a test
// that has started no thread: setenv/getenv race otherwise, which is what clang-tidy's
// concurrency-mt-unsafe warns about, and why the calls are confined here.
class ScopedEnv {
public:
    ScopedEnv(std::string name, const std::string& value) : name_{std::move(name)} {
        if (const char* old = std::getenv(name_.c_str())) { // NOLINT(concurrency-mt-unsafe)
            old_ = old;
        }
        ok_ = ::setenv(name_.c_str(), value.c_str(), 1) == 0; // NOLINT(concurrency-mt-unsafe)
    }

    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;
    ScopedEnv(ScopedEnv&&) = delete;
    ScopedEnv& operator=(ScopedEnv&&) = delete;

    ~ScopedEnv() {
        if (old_) {
            ::setenv(name_.c_str(), old_->c_str(), 1); // NOLINT(concurrency-mt-unsafe)
        } else {
            ::unsetenv(name_.c_str()); // NOLINT(concurrency-mt-unsafe)
        }
    }

    [[nodiscard]] bool ok() const { return ok_; }

private:
    std::string name_;
    std::optional<std::string> old_;
    bool ok_ = false;
};

} // namespace lol::config::test
