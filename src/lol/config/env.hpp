#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace lol::config {

// Reads one environment variable; empty values count as unset. Injected so tests never touch the
// process environment.
using EnvLookup = std::function<std::optional<std::string>(std::string_view name)>;

// The real environment (getenv).
[[nodiscard]] EnvLookup process_env();

} // namespace lol::config
