#pragma once

#include "lol/config/config.hpp"
#include "lol/config/env.hpp"

#include <vector>

namespace lol::config {

// The implicit `env` profile (02 § Config): each provider key found in the environment becomes a
// provider named `env.<provider>`, in this order:
//   ANTHROPIC_API_KEY, or ANTHROPIC_BASE_URL + ANTHROPIC_AUTH_TOKEN → env.anthropic
//   OPENAI_API_KEY [+ OPENAI_BASE_URL]                              → env.openai
//   OPENROUTER_API_KEY                                              → env.openrouter
//   ZAI_API_KEY                                                     → env.zai
// Keys stay `$VAR` specs: the value is read by KeyResolver, never copied here.
[[nodiscard]] std::vector<Provider> env_providers(const EnvLookup& env);

// The config's providers, then the env providers whose variable no config key already names.
// Config providers come first: they are the user's explicit choice.
[[nodiscard]] std::vector<Provider> all_providers(const Config& config, const EnvLookup& env);

} // namespace lol::config
