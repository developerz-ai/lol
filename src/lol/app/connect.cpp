#include "lol/app/connect.hpp"

#include "lol/net/url.hpp"
#include "lol/os/places.hpp"
#include "lol/proc/spawn.hpp"
#include "lol/provider/endpoint.hpp"
#include "lol/provider/error.hpp"
#include "lol/tools/process.hpp"
#include "lol/version.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <boost/asio/cancel_after.hpp>
#include <boost/asio/cancellation_state.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <boost/json/value.hpp>
#include <boost/system/error_code.hpp>
#include <boost/system/system_error.hpp>
#include <boost/url/encode.hpp>
#include <boost/url/rfc/unreserved_chars.hpp>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <initializer_list>
#include <span>
#include <utility>
#include <vector>

extern char**
    environ; // NOLINT(readability-redundant-declaration): POSIX, not in <unistd.h> on all libcs

namespace lol::app {

namespace {

namespace asio = boost::asio;
namespace json = boost::json;
using std::chrono::seconds;

constexpr std::string_view kDeviceCode = "urn:ietf:params:oauth:grant-type:device_code";
constexpr std::string_view kClientId = "lol";

constexpr std::size_t kMaxAnswer = std::size_t{64} << 10U;
constexpr std::size_t kMaxName = 80; // what a router shows of a client and a machine
constexpr std::size_t kMaxLink = 512;
constexpr std::size_t kMaxUserCode = 32;
constexpr std::size_t kMinKey = 8; // a shorter one would not be scrubbed (config/scrub.hpp)
constexpr std::size_t kMaxKey = 4096;

constexpr seconds kUsualInterval{5}; // the RFC's, when the server names none
constexpr seconds kMaxInterval{60};
constexpr seconds kSlowDown{5};
constexpr seconds kMaxLifetime{30 * 60};
constexpr seconds kLongestKey{std::chrono::years{100}};

// The awaiting coroutine was cancelled: its next wait would throw.
bool is_stopped(const asio::cancellation_state& state) {
    return state.cancelled() != asio::cancellation_type::none;
}

// One request, its answer bounded in time and size. Too large, a 2xx comes without its body, as it
// is no answer of a sign-in, and an error with the start of it: the status is what counts. No
// redirect is followed: no other host answers for the one that was typed, or gets the code.
asio::awaitable<std::expected<net::Response, net::Error>>
exchange(provider::Transport& transport, net::Request request, std::chrono::milliseconds within) {
    request.headers.push_back({.name = "Accept", .value = "application/json"});
    request.follow_redirects = false;
    std::string body;
    const auto collect = [&body](std::span<const char> chunk) {
        if (chunk.size() > kMaxAnswer - body.size()) {
            body.clear();
            return net::Next::stop;
        }
        body.append(chunk.data(), chunk.size());
        return net::Next::more;
    };
    std::expected<net::Response, net::Error> response =
        std::unexpected(net::make_error(net::Code::cancelled, {}));
    try {
        response = co_await asio::co_spawn(co_await asio::this_coro::executor,
                                           transport.stream(std::move(request), collect),
                                           asio::cancel_after(within, asio::use_awaitable));
    } catch (const boost::system::system_error& e) {
        if (e.code() != asio::error::operation_aborted) {
            throw;
        }
    }
    if (is_stopped(
            co_await asio::this_coro::cancellation_state)) { // also when it came all the same
        co_return std::unexpected(net::make_error(net::Code::cancelled, "cancelled"));
    }
    if (!response && response.error().code == net::Code::cancelled) {
        co_return std::unexpected(
            net::make_error(net::Code::timeout,
                            std::format("no whole answer within {} s",
                                        std::chrono::ceil<seconds>(within).count())));
    }
    if (!response) {
        co_return response;
    }
    if (response->status / 100 == 2) { // any other status has its body in the response
        response->body = std::move(body);
    }
    response->body.resize(std::min(response->body.size(), kMaxAnswer));
    co_return response;
}

net::Request form_post(const std::string& url,
                       std::initializer_list<std::pair<std::string_view, std::string_view>> form) {
    net::Request request{.method = net::Method::post, .url = url};
    request.headers.push_back(
        {.name = "Content-Type", .value = "application/x-www-form-urlencoded"});
    for (const auto& [name, value] : form) {
        request.body += std::format("{}{}={}",
                                    request.body.empty() ? "" : "&",
                                    name,
                                    boost::urls::encode(value, boost::urls::unreserved_chars));
    }
    return request;
}

// Empty when the body is no JSON object.
json::object object_of(std::string_view body) {
    boost::system::error_code ec{};
    auto value = json::parse(body, ec);
    return !ec && value.is_object() ? std::move(value.get_object()) : json::object{};
}

std::string text_at(const json::object& object, std::string_view key) {
    const auto* value = object.if_contains(key);
    const auto* text = value == nullptr ? nullptr : value->if_string();
    return text == nullptr ? std::string{} : std::string{*text};
}

// 0 when it is missing, no number or negative; `most` when it is more, as a sum of what a server
// says could overflow.
seconds seconds_at(const json::object& object, std::string_view key, seconds most) {
    const auto* value = object.if_contains(key);
    if (value == nullptr || !value->is_number()) {
        return seconds{0};
    }
    boost::system::error_code ec{};
    const auto count = value->to_number<double>(ec);
    return ec ? seconds{0}
              : seconds{static_cast<seconds::rep>(
                    std::clamp(count, 0.0, static_cast<double>(most.count())))};
}

// One word of plain ASCII: nothing that moves a cursor, colours, breaks a line or reads backwards.
bool plain(std::string_view text, std::size_t most) {
    return !text.empty() && text.size() <= most &&
           std::ranges::all_of(text, [](char c) { return c > ' ' && c <= '~'; });
}

// What a browser is sent to. `https://bank.example@evil.example` would show one host and open
// another, so a link with a user in it is none.
bool good_link(std::string_view text) {
    const auto url = plain(text, kMaxLink)
                         ? net::parse_url(text)
                         : std::unexpected(net::make_error(net::Code::bad_url, ""));
    return url && url->userinfo.empty() &&
           provider::check_endpoint({.base_url = std::string{text}}).has_value();
}

// The characters of a bearer token (RFC 6750). `$` and `!` are none of them: in config.toml a key
// that starts with one is a variable, or a command to run.
bool good_key(std::string_view key) {
    return key.size() >= kMinKey && key.size() <= kMaxKey && std::ranges::all_of(key, [](char c) {
               return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
                      std::string_view{"-._~+/="}.contains(c);
           });
}

// One line, with the reason an OAuth error gives in words before its code.
std::string said(const net::Response& response) {
    const auto body = object_of(response.body);
    const auto words = text_at(body, "error_description");
    return provider::describe(
        {.kind = provider::ErrorKind::http,
         .status = static_cast<int>(response.status),
         .body = words.empty() ? response.body
                               : json::serialize(json::object{{"message", words},
                                                              {"code", text_at(body, "error")}})});
}

NoKey failed(const DeviceGrant& grant, std::string_view why) {
    return {.end = NoKey::End::failed,
            .why = std::format("cannot sign in at {}: {}", grant.origin, why),
            .look = "try again, or make a key in its console and put it in ~/.lol/config.toml"};
}

// Of a call that got no answer: about a certificate net knows what to do.
NoKey failed(const DeviceGrant& grant, const net::Error& error) {
    auto out = failed(grant, std::string_view{error.message});
    if (auto fix = provider::from_net(error, {}).fix; !fix.empty()) {
        out.look = std::move(fix);
    }
    return out;
}

NoKey ended(NoKey::End end, std::string why) {
    return {.end = end, .why = std::move(why), .look = {}};
}

NoKey stopped() {
    return ended(NoKey::End::stopped, "sign-in cancelled");
}

// The answer to the start of a sign-in.
struct Pending {
    std::string device_code;
    std::string user_code;
    std::string link;
    bool code_in_link = false;
    seconds lifetime{};
    seconds interval{};
};

std::expected<Pending, std::string> read_pending(const net::Response& response) {
    const auto answer = object_of(response.body);
    Pending out{.device_code = text_at(answer, "device_code"),
                .user_code = text_at(answer, "user_code"),
                .link = text_at(answer, "verification_uri_complete"),
                .code_in_link = true,
                .lifetime = seconds_at(answer, "expires_in", kMaxLifetime),
                .interval = seconds_at(answer, "interval", kMaxInterval)};
    if (out.interval < seconds{1}) {
        out.interval = kUsualInterval;
    }
    if (out.link.empty()) { // optional: the code is then typed on the page
        out.link = text_at(answer, "verification_uri");
        out.code_in_link = false;
    }
    if (out.device_code.empty() || out.device_code.size() > kMaxKey) {
        return std::unexpected("its answer has no device code");
    }
    if (!plain(out.user_code, kMaxUserCode)) {
        return std::unexpected("its answer has no code to show");
    }
    if (out.lifetime < seconds{1}) {
        return std::unexpected("its answer does not say how long the code is valid");
    }
    if (!good_link(out.link)) {
        return std::unexpected("the page it names is no plain https:// link");
    }
    return out;
}

bool has_device_grant(const json::object& metadata) {
    const auto* grants = metadata.if_contains("grant_types_supported");
    const auto* listed = grants == nullptr ? nullptr : grants->if_array();
    return listed != nullptr && std::ranges::any_of(*listed, [](const json::value& grant) {
               const auto* name = grant.if_string();
               return name != nullptr && std::string_view{*name} == kDeviceCode;
           });
}

std::string time_of(seconds time) {
    return time < seconds{60}
               ? std::format("{} s", time.count())
               : std::format("{} min", std::chrono::floor<std::chrono::minutes>(time).count());
}

} // namespace

asio::awaitable<std::expected<std::optional<DeviceGrant>, NoList>>
find_sign_in(provider::Transport& transport,
             config::Provider provider,
             net::ProxyConfig proxy,
             std::chrono::milliseconds answer_within) {
    const auto url = net::parse_url(provider.url);
    if (!url) {
        co_return std::unexpected(
            NoList{.why = url.error().message, .look = {}, .change = {}, .key = false});
    }
    auto request =
        provider::http_get(url->origin() + "/.well-known/oauth-authorization-server", {});
    const auto response = co_await exchange(transport, std::move(request), answer_within);
    if (!response && provider::kind_of(response.error().code) == provider::ErrorKind::broken) {
        co_return std::nullopt; // it answered: whether it is a provider, its key will tell
    }
    if (!response) {
        co_return std::unexpected(
            no_list(provider, provider::from_net(response.error(), provider.name), proxy));
    }
    // A router whose proxy answers for it while it restarts: asking for a key would send the user
    // for one he does not need.
    if (response->status >= 502 && response->status <= 504) {
        co_return std::unexpected(no_list(provider,
                                          {.kind = provider::ErrorKind::http,
                                           .status = static_cast<int>(response->status),
                                           .body = response->body},
                                          proxy));
    }
    if (response->status != 200) {
        co_return std::nullopt;
    }
    const auto metadata = object_of(response->body); // empty for a web page
    DeviceGrant out{.origin = shown_origin(*url),
                    .device_url = text_at(metadata, "device_authorization_endpoint"),
                    .token_url = text_at(metadata, "token_endpoint")};
    if (!has_device_grant(metadata) || out.device_url.empty() || out.token_url.empty()) {
        co_return std::nullopt;
    }
    for (const auto* endpoint : {&out.device_url, &out.token_url}) {
        const auto there = net::parse_url(*endpoint);
        if (!there) {
            co_return std::unexpected(NoList{.why = "the sign-in it offers has a broken address",
                                             .look = {},
                                             .change = {},
                                             .key = false});
        }
        if (there->origin() != url->origin()) {
            const auto other = shown_origin(*there);
            co_return std::unexpected(
                NoList{.why = std::format("its sign-in is at {}, not at {}", other, out.origin),
                       .look = std::format("if that is the router's own address: {}",
                                           connect_command(other, provider.profile)),
                       .change = {},
                       .key = false});
        }
    }
    co_return out;
}

asio::awaitable<std::expected<std::string, NoKey>>
sign_in(provider::Transport& transport,
        provider::Clock& clock,
        DeviceGrant grant,
        std::string machine,
        std::function<void(std::string_view line)> say,
        std::chrono::milliseconds answer_within,
        std::function<bool(const std::string& link)> open) {
    const auto client = std::format("lol {}", kVersion).substr(0, kMaxName);
    machine.resize(std::min(machine.size(), kMaxName));
    grant.profile.resize(std::min(grant.profile.size(), kMaxName));
    auto start = form_post(grant.device_url,
                           {{"client_id", kClientId},
                            {"client_name", client},
                            {"device_name", machine},
                            {"profile", grant.profile}}); // empty: none, as if left out
    const auto started = co_await exchange(transport, std::move(start), answer_within);
    if (!started) {
        co_return std::unexpected(started.error().code == net::Code::cancelled
                                      ? stopped()
                                      : failed(grant, started.error()));
    }
    if (started->status != 200) {
        co_return std::unexpected(failed(grant, said(*started)));
    }
    const auto pending = read_pending(*started);
    if (!pending) {
        co_return std::unexpected(failed(grant, pending.error()));
    }
    // good_link() let it through: one word of plain ASCII that starts with http.
    say(open && open(pending->link) ? "  your browser opens; sign in and approve, here or on any "
                                      "other machine:"
                                    : "  sign in to let lol in, in any browser:");
    say("    " + pending->link);
    say(std::format("  {} {} · valid for {} · waiting…",
                    pending->code_in_link ? "the page shows the code" : "type this code there:",
                    pending->user_code,
                    time_of(pending->lifetime)));

    const auto poll = form_post(grant.token_url,
                                {{"grant_type", kDeviceCode},
                                 {"device_code", pending->device_code},
                                 {"client_id", kClientId}});
    const auto until = clock.now() + pending->lifetime;
    auto interval = pending->interval;
    std::string trouble; // the last failure, when that is what the wait ended on
    while (true) {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(until - clock.now());
        const bool slept = co_await clock.sleep_for(
            std::clamp<std::chrono::milliseconds>(left, std::chrono::milliseconds{0}, interval));
        if (!slept || is_stopped(co_await asio::this_coro::cancellation_state)) {
            co_return std::unexpected(stopped());
        }
        const bool last = clock.now() >= until; // approved in its last seconds, it still counts
        const auto answer = co_await exchange(transport, poll, answer_within);
        if (!answer) {
            const auto& error = answer.error();
            if (error.code == net::Code::cancelled) {
                co_return std::unexpected(stopped());
            }
            if (provider::kind_of(error.code) != provider::ErrorKind::transport) {
                co_return std::unexpected(failed(grant, error));
            }
            trouble = error.message;
        } else {
            const auto body = object_of(answer->body);
            const auto why = text_at(body, "error");
            if (answer->status == 200) {
                auto key = text_at(body, "access_token");
                if (!good_key(key)) {
                    co_return std::unexpected(failed(grant, "its answer holds no usable key"));
                }
                if (const auto lasts = seconds_at(body, "expires_in", kLongestKey);
                    lasts > seconds{0}) { // else it works until it is revoked
                    say(std::format("  signed in · the key works until {:%d %b %Y}",
                                    std::chrono::floor<std::chrono::days>(clock.now() + lasts)));
                }
                co_return key;
            }
            if (why == "access_denied") {
                co_return std::unexpected(ended(
                    NoKey::End::denied, std::format("the sign-in was denied at {}", grant.origin)));
            }
            trouble.clear();
            if (why == "slow_down" || answer->status == 429) {
                interval += kSlowDown;
            } else if (answer->status >= 500 || answer->status == 408) {
                trouble = said(*answer);
            } else if (why != "authorization_pending" && why != "expired_token") {
                co_return std::unexpected(failed(grant, said(*answer)));
            }
            if (why == "expired_token") {
                break;
            }
        }
        if (last) {
            break;
        }
    }
    co_return std::unexpected(
        ended(NoKey::End::expired,
              trouble.empty()
                  ? std::string{"the code expired before anybody signed in"}
                  : std::format("the code expired; {} last said: {}", grant.origin, trouble)));
}

bool open_in_browser(const std::string& link) {
    // NOLINTBEGIN(concurrency-mt-unsafe): nothing in lol writes the environment
    const auto is_set = [](const char* name) {
        const char* value = std::getenv(name);
        return value != nullptr && *value != '\0';
    };
    // NOLINTEND(concurrency-mt-unsafe)
    if (::isatty(STDIN_FILENO) == 0 || is_set("SSH_CONNECTION") || is_set("SSH_TTY") ||
        (!os::kScreens.empty() && std::ranges::none_of(os::kScreens, is_set))) {
        return false;
    }
    const auto opener = tools::find_program(os::kOpener);
    if (opener.empty()) {
        return false;
    }
    std::vector<std::string> env;
    for (char* const* var = environ; *var != nullptr; ++var) {
        env.emplace_back(*var);
    }
    // The shell puts it in the background and ends: the browser it may start outlives lol.
    const auto shell = proc::spawn({.exe = "/bin/sh",
                                    .argv = {"sh", "-c", R"("$0" "$1" &)", opener.string(), link},
                                    .env = std::move(env)},
                                   {});
    if (!shell) {
        return false;
    }
    int status = 0;
    while (::waitpid(*shell, &status, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

} // namespace lol::app
