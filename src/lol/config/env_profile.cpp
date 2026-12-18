#include "lol/config/env_profile.hpp"

#include <algorithm>
#include <string>
#include <utility>

namespace lol::config {

namespace {

Provider env_provider(std::string_view name, std::string url, std::string_view key_var) {
    return Provider{.name = std::string{kEnvProfile} + "." + std::string{name},
                    .profile = std::string{kEnvProfile},
                    .url = std::move(url),
                    .key = "$" + std::string{key_var}};
}

} // namespace

std::vector<Provider> env_providers(const EnvLookup& env) {
    std::vector<Provider> providers;
    const auto anthropic_url = env("ANTHROPIC_BASE_URL");
    if (env("ANTHROPIC_API_KEY")) {
        providers.push_back(env_provider(
            "anthropic", anthropic_url.value_or("https://api.anthropic.com"), "ANTHROPIC_API_KEY"));
    } else if (anthropic_url && env("ANTHROPIC_AUTH_TOKEN")) {
        providers.push_back(env_provider("anthropic", *anthropic_url, "ANTHROPIC_AUTH_TOKEN"));
    }
    if (env("OPENAI_API_KEY")) {
        providers.push_back(
            env_provider("openai",
                         env("OPENAI_BASE_URL").value_or("https://api.openai.com/v1"),
                         "OPENAI_API_KEY"));
    }
    if (env("OPENROUTER_API_KEY")) {
        providers.push_back(
            env_provider("openrouter", "https://openrouter.ai/api/v1", "OPENROUTER_API_KEY"));
    }
    if (env("ZAI_API_KEY")) {
        providers.push_back(
            env_provider("zai", "https://api.z.ai/api/coding/paas/v4", "ZAI_API_KEY"));
    }
    return providers;
}

bool sends_bearer(std::string_view key_spec) {
    return key_spec == "$ANTHROPIC_AUTH_TOKEN";
}

std::vector<Provider> all_providers(const Config& config, const EnvLookup& env) {
    auto providers = config.providers;
    for (auto& provider : env_providers(env)) {
        // `key = "$OPENROUTER_API_KEY"` in the file already covers that variable.
        const bool covered = std::ranges::any_of(
            config.providers, [&](const Provider& own) { return own.key == provider.key; });
        if (!covered) {
            providers.push_back(std::move(provider));
        }
    }
    return providers;
}

} // namespace lol::config
