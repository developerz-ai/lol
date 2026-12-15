#include "lol/config/env.hpp"

#include <cstdlib>

namespace lol::config {

EnvLookup process_env() {
    return [](std::string_view name) -> std::optional<std::string> {
        // getenv needs a NUL-terminated name; names are short, so the copy is cheap.
        const std::string key{name};
        const char* value =
            std::getenv(key.c_str()); // NOLINT(concurrency-mt-unsafe): read-only use
        if (value == nullptr || *value == '\0') {
            return std::nullopt;
        }
        return std::string{value};
    };
}

} // namespace lol::config
