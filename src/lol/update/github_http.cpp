#include "lol/update/github_http.hpp"

#include "lol/net/https_client.hpp"
#include "lol/net/url.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>

#include <exception>
#include <format>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace lol::update {

namespace {

namespace asio = boost::asio;

// The URL as errors show it: scheme, host, port and path, rebuilt from the parsed URL, so
// userinfo, the query and the fragment (where signed download URLs keep their credentials)
// never reach a message. A URL that does not parse shows as a fixed placeholder.
std::string shown(std::string_view url) {
    const auto parsed = net::parse_url(url);
    if (!parsed) {
        return "<invalid URL>";
    }
    const std::string_view target = parsed->target;
    return std::format("{}{}", parsed->origin(), target.substr(0, target.find('?')));
}

// "https://host:port", the credential boundary; nullopt for what does not parse.
std::optional<std::string> origin_of(std::string_view url) {
    auto parsed = net::parse_url(url);
    if (!parsed) {
        return std::nullopt;
    }
    return parsed->origin();
}

// `from_api`: the final response (after redirects) came from the API origin, so GitHub API
// semantics (404 = no release, x-ratelimit-*) apply; a CDN's 404 or 429 is just a status.
Error status_error(const std::string& url,
                   const net::Response& response,
                   bool from_api,
                   bool authed) {
    const bool rate_limited = from_api && (response.status == 403 || response.status == 429) &&
                              response.header("x-ratelimit-remaining").value_or("") == "0";
    if (rate_limited) {
        return Error{.code = Code::network,
                     .message = "GitHub API rate limit reached",
                     .fix = authed ? "wait an hour, or use another GITHUB_TOKEN"
                                   : "wait an hour, or: GITHUB_TOKEN=$(gh auth token) lol update"};
    }
    if (response.status == 404 && from_api) {
        return Error{.code = Code::network,
                     .message = std::format("no published release found ({})", shown(url)),
                     .fix = {}};
    }
    return Error{.code = Code::network,
                 .message = std::format("GET {}: HTTP {}", shown(url), response.status),
                 .fix = {}};
}

using Result = std::expected<net::Response, net::Error>;

// A plain coroutine, not a capturing lambda: the frame owns its parameters.
asio::awaitable<void> fetch(net::HttpsClient* client,
                            net::Request request,
                            std::function<bool(std::span<const char>)> on_chunk,
                            std::optional<Result>* out) {
    out->emplace(
        co_await client->stream(std::move(request), [&on_chunk](std::span<const char> piece) {
            return on_chunk(piece) ? net::Next::more : net::Next::stop;
        }));
}

std::string what(const std::exception_ptr& thrown) {
    try {
        std::rethrow_exception(thrown);
    } catch (const std::exception& e) {
        return e.what();
    } catch (...) {
        return "unknown exception";
    }
}

} // namespace

bool is_api_url(std::string_view url, std::string_view api_origin) {
    const auto api = origin_of(api_origin);
    return api.has_value() && origin_of(url) == api;
}

struct GithubHttp::Impl {
    // Declared before the client: the client's sockets must die before their io_context.
    asio::io_context io;
    net::HttpsClient client;
    std::optional<std::string> token;
    std::string api_origin;
    std::chrono::milliseconds idle_timeout;

    Impl(const net::ClientOptions& options,
         std::optional<std::string> t,
         std::string_view origin,
         std::chrono::milliseconds idle)
        : client(options), token(std::move(t)), api_origin(origin), idle_timeout(idle) {}

    [[nodiscard]] bool is_api(std::string_view url) const { return is_api_url(url, api_origin); }
};

GithubHttp::GithubHttp(const net::ClientOptions& options,
                       std::optional<std::string> token,
                       std::string_view api_origin,
                       std::chrono::milliseconds idle_timeout)
    : impl_(std::make_unique<Impl>(options, std::move(token), api_origin, idle_timeout)) {
}

GithubHttp::~GithubHttp() = default;

std::expected<std::string, Error> GithubHttp::get(const std::string& url, std::size_t max_bytes) {
    const bool api = impl_->is_api(url);
    const std::string token = api ? impl_->token.value_or(std::string{}) : std::string{};
    const bool authed = !token.empty();
    net::Request request{
        .method = net::Method::get, .url = url, .idle_timeout = impl_->idle_timeout};
    if (api) {
        request.headers.push_back({.name = "Accept", .value = "application/vnd.github+json"});
        request.headers.push_back({.name = "X-GitHub-Api-Version", .value = "2022-11-28"});
    }
    if (authed) {
        request.headers.push_back({.name = "Authorization", .value = "Bearer " + token});
    }

    std::string body;
    bool too_large = false;
    auto on_chunk = [&](std::span<const char> chunk) {
        if (body.size() + chunk.size() > max_bytes) {
            too_large = true;
            return false;
        }
        body.append(chunk.data(), chunk.size());
        return true;
    };

    std::optional<Result> result;
    std::exception_ptr thrown;
    asio::co_spawn(impl_->io,
                   fetch(&impl_->client, std::move(request), on_chunk, &result),
                   [&](std::exception_ptr e) { thrown = std::move(e); });
    impl_->io.restart();
    impl_->io.run();
    if (thrown) {
        return std::unexpected(Error{.code = Code::network,
                                     .message = std::format("GET {}: {}", shown(url), what(thrown)),
                                     .fix = {}});
    }
    if (!result) {
        return std::unexpected(
            Error{.code = Code::network,
                  .message = std::format("GET {}: request did not finish", shown(url)),
                  .fix = {}});
    }
    if (too_large) {
        return std::unexpected(
            Error{.code = Code::network,
                  .message = std::format("GET {}: body is over {} bytes", shown(url), max_bytes),
                  .fix = {}});
    }
    auto& response = *result;
    if (!response) {
        return std::unexpected(
            Error{.code = Code::network,
                  .message = std::format("GET {}: {}", shown(url), response.error().message),
                  .fix = response.error().fix});
    }
    // Whether the request that got this answer carried the token: net leaves it behind at the first
    // redirect to another origin, and an answer from there on says nothing about it.
    const bool carried = authed && !response->credentials_dropped;
    if (response->status == 401 && carried) {
        // An expired GITHUB_TOKEN left in the shell: these releases are public and need none.
        impl_->token.reset();
        return get(url, max_bytes);
    }
    if (response->status != 200) {
        return std::unexpected(status_error(url, *response, impl_->is_api(response->url), carried));
    }
    return body;
}

} // namespace lol::update
