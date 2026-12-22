#pragma once

#include "lol/config/config.hpp"

#include <algorithm>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace lol::app {

// Env var names that hold provider keys: never passed to a tool's child.
[[nodiscard]] std::vector<std::string>
secret_env_names(const std::vector<config::Provider>& providers,
                 const std::optional<config::Search>& search);

// The names of the env vars that hold provider keys, which no child process of lol's gets. One that
// was ever kept stays kept: a key the session used is not handed on once the config drops it. Any
// thread.
class SecretEnv {
public:
    void add(std::span<const std::string> names) {
        const std::scoped_lock lock(mutex_);
        for (const auto& name : names) {
            if (!std::ranges::contains(names_, name)) {
                names_.push_back(name);
            }
        }
    }

    [[nodiscard]] std::vector<std::string> names() const {
        const std::scoped_lock lock(mutex_);
        return names_;
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::string> names_; // guarded by mutex_
};

} // namespace lol::app
