#include "lol/app/secret_env.hpp"

#include <algorithm>
#include <utility>

namespace lol::app {

std::vector<std::string> secret_env_names(const std::vector<config::Provider>& providers,
                                          const std::optional<config::Search>& search) {
    std::vector<std::string> names;
    if (search && search->brave.starts_with('$') && search->brave.size() > 1) {
        names.emplace_back(search->brave.substr(1));
    }
    for (const auto& p : providers) {
        if (p.key.starts_with('$') && p.key.size() > 1) {
            names.emplace_back(p.key.substr(1));
        }
    }
    std::ranges::sort(names);
    const auto dup = std::ranges::unique(names);
    names.erase(dup.begin(), dup.end());
    return names;
}

} // namespace lol::app
