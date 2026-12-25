#pragma once

#include "lol/app/provider_fix.hpp"
#include "lol/config/config.hpp"
#include "lol/net/proxy.hpp"
#include "lol/provider/seams.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

// Signing in to a router from a machine without a browser: the OAuth 2.0 device grant (RFC 8628,
// decisions 026 and 028, 02 § Signing in to a router). lol shows a link and a code, a person
// approves them in any browser, and the router gives lol a key. Whatever the server says is checked
// before it is used: it goes to a terminal and into config.toml.
namespace lol::app {

// A sign-in a server offers, both endpoints at the origin that was asked.
struct DeviceGrant {
    std::string origin; // as one types it: "https://router.example.com"
    std::string device_url;
    std::string token_url;
    std::string profile{}; // what the key is for: the router may name it so
};

// How long one answer may take in all: a server that sends a byte now and then would hold lol past
// any idle timeout.
inline constexpr std::chrono::milliseconds kAnswerWithin{30'000};

// Asks the origin of `provider`'s url (RFC 8414). nullopt: it has no such sign-in, so its key is
// typed. An error: nobody answers there, or the sign-in is at another origin.
[[nodiscard]] boost::asio::awaitable<std::expected<std::optional<DeviceGrant>, NoList>>
find_sign_in(provider::Transport& transport,
             config::Provider provider,
             net::ProxyConfig proxy,
             std::chrono::milliseconds answer_within = kAnswerWithin);

// Why a sign-in gave no key.
struct NoKey {
    enum class End : std::uint8_t {
        stopped, // the awaiting coroutine was cancelled: Ctrl-C
        denied,
        expired,
        failed, // the server's answers cannot be used
    };
    End end = End::failed;
    std::string why;
    std::string look; // what to see to before another try; may be empty
};

// Shows the link and the code through `say`, and waits until it is approved, denied or too old. A
// key that expires: until when. `open`, where a browser may be on this machine, gets the link and
// answers whether one opens it.
// `machine` ("me@laptop") is what the page calls this one. The key is the caller's to check.
[[nodiscard]] boost::asio::awaitable<std::expected<std::string, NoKey>>
sign_in(provider::Transport& transport,
        provider::Clock& clock,
        DeviceGrant grant,
        std::string machine,
        std::function<void(std::string_view line)> say,
        std::chrono::milliseconds answer_within = kAnswerWithin,
        std::function<bool(const std::string& link)> open = {});

// In the browser of whoever sits at this machine: not over ssh, and not without a screen or a
// terminal. False: nothing was started.
[[nodiscard]] bool open_in_browser(const std::string& link);

} // namespace lol::app
