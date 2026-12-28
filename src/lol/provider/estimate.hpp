#pragma once

// What a call came to, counted by lol from its bytes: for a reply the provider reported no usage
// of (cut off, stopped with Esc, or a server that never says). Two counts, for two readers: what
// it likely used, which is shown as an estimate, and a high count, which is what a spending cap
// adds up: three bytes a token, under what text and code come to. No strict bound: one byte can be
// a token, and a cap that counted so would end a run at the first cut reply of a long session.

#include "lol/provider/message.hpp"
#include "lol/provider/request.hpp"

#include <cstddef>

namespace lol::provider {

struct Estimate {
    Usage likely{};
    Usage most{};

    bool operator==(const Estimate&) const = default;
};

// `received`: the bytes of output that came. An input count the provider did report stands. An
// output count stands unless the bytes say more: a reply that was cut has only the one from its
// start (Anthropic: 1).
[[nodiscard]] Estimate
estimate_usage(const Request& request, std::size_t received, const Usage& reported = {});

// The bytes a message's text, thinking, calls and results come to, pictures left out.
[[nodiscard]] std::size_t text_bytes(const Message& message);

// About how long the body of `request` is, in any format, and rather more than less: a body that
// outgrows it is copied while it is written.
[[nodiscard]] std::size_t body_bytes(const Request& request);

} // namespace lol::provider
