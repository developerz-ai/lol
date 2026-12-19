#pragma once

#include "lol/config/config.hpp"
#include "lol/config/env.hpp"

#include <string_view>
#include <vector>

namespace lol::config {

// The implicit `env` profile (02 § Config): each provider key found in the environment becomes a
// provider named `env.<provider>`, in this order:
//   ANTHROPIC_API_KEY (x-api-key), or ANTHROPIC_BASE_URL + ANTHROPIC_AUTH_TOKEN (Bearer)
//                                                                   → env.anthropic
//   OPENAI_API_KEY [+ OPENAI_BASE_URL]                              → env.openai
//   OPENROUTER_API_KEY                                              → env.openrouter
//   ZAI_API_KEY                                                     → env.zai
// Keys stay `$VAR` specs: the value is read by KeyResolver, never copied here.
[[nodiscard]] std::vector<Provider> env_providers(const EnvLookup& env);

// The key is a token sent as `Authorization: Bearer` in the Anthropic format, not an API key sent
// as x-api-key: `$ANTHROPIC_AUTH_TOKEN`, from the environment or named in the config, as Claude
// Code reads it.
[[nodiscard]] bool sends_bearer(std::string_view key_spec);

// The config's providers, then the env providers whose variable no config key already names.
// Config providers come first: they are the user's explicit choice.
[[nodiscard]] std::vector<Provider> all_providers(const Config& config, const EnvLookup& env);

} // namespace lol::config
