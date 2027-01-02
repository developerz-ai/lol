#pragma once

// Why a provider call failed, with what the router needs to decide: retry, fail over, park, or
// surface.

#include "lol/net/https_client.hpp"
#include "lol/provider/message.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::provider {

enum class ErrorKind : std::uint8_t {
    transport, // no response: DNS, connect, TLS, reset, idle timeout
    cancelled, // the turn's cancellation signal fired
    http,      // a non-2xx response; `status` and `body` hold it
    stream,    // an error event inside a 2xx stream
    truncated, // the body ended without a stop
    config,    // nothing to call (empty model list, mixed profiles)
    store,     // lol.db could not be read or written
    broken,    // no usable response, the same each time: bad URL, redirects, malformed, too large
    trust,     // this machine rules its certificate out, for as long as lol runs (net::Code::trust)
    key,       // its key cannot be read: the command for it failed
    unset,     // nor this one: its variable is not set, for as long as lol runs
};

struct Error {
    ErrorKind kind = ErrorKind::transport;
    int status = 0;
    std::string message{};
    std::string body{};
    std::vector<net::Header> headers{};
    bool output_started = false; // a byte of model output already reached the caller
    std::string provider{};
    std::string model{};
    Usage usage{}; // what the provider had reported before the call failed
    // Of a reply that was cut off, or stopped with Esc once the request was out, which is billed
    // all the same: what it likely used, and the most it can have used (estimate.hpp). Else empty.
    Usage likely{};
    Usage at_most{};
    // Its quota is used up until then, longer than this caller waits (Request::longest_park): the
    // run goes on with another model, and nobody asks this one again before.
    std::optional<std::chrono::system_clock::time_point> back_at{};
    // over_size(): the bytes of the request that was refused.
    std::size_t request_bytes = 0;
    // The picture a refusal names by its place in the request: its ordinal among the request's
    // pictures, in order (named_image).
    std::optional<std::size_t> image{};
    // Its provider answers other requests: it breaks on this one, and no wait cures that. What
    // may_be_the_request() turned out to be (Router::stream).
    bool only_this = false;
    // Of such a one: since when it has, without another kind of failure in between.
    std::optional<std::chrono::system_clock::time_point> broken_since{};
    // What stands in for that model and fails_for_good(): in the way of nothing, but the user has
    // to know.
    std::vector<Error> no_help{};
    // What net says to do about it, when it is about certificates: no provider is to blame for one.
    std::string fix{};
    // Its server held the line for so long with keep-alives and sent nothing else, so lol hung up;
    // 0: it is about something else.
    std::chrono::milliseconds silent{0};
};

[[nodiscard]] std::string_view to_string(ErrorKind kind);

// The picture a refusal's body names by where it sits in `sent` (`messages.3.content.1…`,
// `messages.[3].content.[1]`, the Responses `input.3…`): its ordinal among the pictures of the
// request, in order, nested tool results included. None when the body names no picture's place.
[[nodiscard]] std::optional<std::size_t> named_image(std::string_view error_body,
                                                     std::string_view sent);

// The kind of a call that got no response: transport when the network may come back (DNS,
// connect, TLS, timeout, a closed connection, the proxy), trust or broken when asking again gets
// the same.
[[nodiscard]] ErrorKind kind_of(net::Code code);
// `provider` could not be asked at all.
[[nodiscard]] Error from_net(const net::Error& error, std::string_view provider);

// Only the user can put it right: the balance is empty, the plan has expired or does not cover the
// model. A 402, or a vendor's own words for it: few send a 402, and a 429 read as a rate limit
// would be waited for without end.
[[nodiscard]] bool out_of_credit(const Error& error);

// The provider's filter, or the model itself, declined what the request holds: a word of the
// user's, or, far more often, a page or a file a tool brought in. No key, money or wait changes
// that, and the same bytes get the same answer: another model, or a request without that part, may
// not. Said with a 403, a 400, inside a stream, or as the reply's stop reason (Provider::stream
// makes that an error too).
[[nodiscard]] bool refuses_content(const Error& error);

// One request larger than the key may send in a minute: OpenAI (429) and Groq (413), "Request too
// large for … on tokens per min (TPM): Limit 30000, Requested 45123". No wait makes it fit, a
// shorter one does (is_context_overflow).
[[nodiscard]] bool over_rate_size(const Error& error);

// More bytes than the host takes, however few tokens they are: Anthropic's 413 above 32 MB, where
// the pictures of a long conversation lead, Gemini's 400 above 20 MB, or a proxy's own limit
// (nginx: 1 MB unless told). A request with fewer bytes passes. Not one that is too long for the
// model (is_context_overflow).
[[nodiscard]] bool over_size(const Error& error);

// Waiting can cure it: 408, 429, every 5xx but 501 and 505, a plan's window that is used up,
// connect-level failures and a stream cut before any output. Not out_of_credit() or
// over_rate_size(). Not what a gateway says no wait cures (GatewayVerdict::retryable false: an
// account needs a login), nor what fails at this one request (Error::only_this).
[[nodiscard]] bool is_retryable(const Error& error);

// A 5xx that leaves open whether the provider is down or breaks on this one request. Not a 503 or
// 529: by its own word it has no room now, and a tiny request may get through where a long one does
// not. Nor what says that asking later helps: a gateway's verdict, a `retry-after`.
[[nodiscard]] bool may_be_the_request(const Error& error);

// The same, after output had started: the reply is lost, and asking again can bring it whole.
[[nodiscard]] bool is_cut_off(const Error& error);

// The same call can work elsewhere: refused content, auth, a key that cannot be read, payment,
// not-found, a certificate this machine rules out, plus everything retryable; never what a gateway
// marked not retryable (the call ends at once with its sentence). Before any output, but for
// refused content: what came of that reply is void, and whoever asks the next model says so
// (EventSink::on_restart).
[[nodiscard]] bool can_fail_over(const Error& error);

// The fault of that model's own account or name (401, 402, 403, 404, ErrorKind::key,
// ErrorKind::unset) or of its host's certificate (ErrorKind::trust), not of the request, and no
// wait cures it. Of one that stands in, it is no reason to give up on who may be back.
[[nodiscard]] bool fails_for_good(const Error& error);

// What a gateway that serves many accounts (multi-ai-router) says of its own refusal, in the
// body's `error.router`: whether the same request can succeed later, and when to ask.
struct GatewayVerdict {
    bool retryable = true;
    std::optional<std::chrono::seconds> retry_after{};
    // The accounts that a clock brings back, by the names their owner gave them; empty: the gateway
    // does not say them.
    std::vector<std::string> cooling{};
};

// A call waits: `model`, as it was asked for (`provider/model`), and what stands in for it have
// used up their quota. The first one of them is back at `until`: the model itself, or `stand_in`.
// `accounts` are that one's, by name (`team plan, spare key`), where a gateway says them.
struct Park {
    std::chrono::system_clock::time_point until{};
    std::string model{};
    std::string stand_in{};
    std::string accounts{};
    std::vector<Error> no_help{}; // Error::no_help
};

// The verdict of an http or stream error whose body carries `error.router`; nullopt otherwise.
[[nodiscard]] std::optional<GatewayVerdict> gateway_verdict(const Error& error);

// A 400 refusing the thinking blocks sent back: their signature is "bound to a different
// conversation" (lol rewrote what came before them) or invalid (signed by another upstream behind
// one gateway). The caller drops every Thinking part, in its stored history too, and sends once
// more; nothing else about the request was wrong.
[[nodiscard]] bool refuses_thinking(const Error& error);

// "mar/glm-5.4: 402 — out of credits (credits_exhausted)": one line for the user, with the
// provider's own message and code taken out of its JSON body, control characters removed, cut to
// 300 bytes. refuses_content(): "mar/glm-5.4: refused the content — …", whatever the status. Behind
// it `Error::fix`, where there is one.
[[nodiscard]] std::string describe(const Error& error);

// One line that cannot move the cursor: control characters (C0, DEL, C1) become spaces, runs of
// spaces one. For what a server said, before it goes into a message.
[[nodiscard]] std::string one_line(std::string_view text);

// Why in a word or two, for a line that names the model already: "503", "content refused",
// "connect timed out".
[[nodiscard]] std::string in_brief(const Error& error);

// Replaces `secret` with "[redacted]": everywhere when 8 characters or longer, as a standalone
// token when shorter. Bodies and headers a provider sends back may echo the key; every Error
// built from a response goes through redact(text, endpoint) before it leaves the provider layer.
[[nodiscard]] std::string redact(std::string text, std::string_view secret);

} // namespace lol::provider
