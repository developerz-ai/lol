#pragma once

#include <string>
#include <string_view>

namespace lol::provider {

// The conversation's name for one provider host: `<id>:<agent>`, id = HMAC-SHA256(secret, host)
// in hex, 32 characters. Stable over retries and a resume at one host (the secret is kept with the
// session), different at each host, so two hosts cannot link a session; never a path, a name or
// a row id. `<agent>` is `main`, `judge` or `pulse` as such, any other agent's name (a worker's
// topic can be a path) HMAC-SHA256(secret, host + '\n' + name) in hex, 24 characters. Never
// longer than 64 characters, OpenAI's limit for a `prompt_cache_key`. Sent as `x-session-id` on
// every model call, and as `prompt_cache_key` where the quirk allows: a gateway keeps the
// conversation (its cache and thinking signatures) on one account. An empty secret is no session:
// the result is empty.
[[nodiscard]] std::string
session_key(std::string_view secret, std::string_view host, std::string_view agent);

// Its `<id>` alone: the session at this host, whichever agent asks.
[[nodiscard]] std::string session_group(std::string_view secret, std::string_view host);

} // namespace lol::provider
