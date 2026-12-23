#include "lol/tools/never_pushing.hpp"

#include <charconv>
#include <cstddef>
#include <format>
#include <string_view>
#include <utility>

namespace lol::tools {

std::vector<std::string> never_pushing(std::vector<std::string> env) {
    static constexpr std::string_view kCount = "GIT_CONFIG_COUNT=";
    std::size_t entries = 0;
    std::erase_if(env, [&entries](const std::string& kv) {
        if (kv.starts_with(kCount)) {
            (void)std::from_chars(kv.data() + kCount.size(), kv.data() + kv.size(), entries);
            return true;
        }
        return kv.starts_with("GH_TOKEN=") || kv.starts_with("GH_ENTERPRISE_TOKEN=");
    });
    // Every URL starts with the empty prefix, so each push goes to a remote helper that nobody has;
    // git's error quotes its name.
    env.push_back(
        std::format("GIT_CONFIG_KEY_{}=url.a-race-entrant-never-pushes::.pushInsteadOf", entries));
    env.push_back(std::format("GIT_CONFIG_VALUE_{}=", entries));
    env.push_back(std::format("{}{}", kCount, entries + 1));
    // Before any login gh has, in a file or a keyring.
    env.emplace_back("GH_TOKEN=a-race-entrant-has-no-login");
    env.emplace_back("GH_ENTERPRISE_TOKEN=a-race-entrant-has-no-login");
    return env;
}

} // namespace lol::tools
