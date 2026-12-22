#pragma once

#include "lol/update/self_update.hpp"

#include <chrono>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace lol::net {
struct ClientOptions;
} // namespace lol::net

namespace lol::update {

inline constexpr std::string_view kGithubApiOrigin = "https://api.github.com";

// Whether `url` is on `api_origin`: same scheme, host and effective port (`:443` is https's
// default), parsed rather than compared as text. False when either does not parse.
[[nodiscard]] bool is_api_url(std::string_view url, std::string_view api_origin);

// update::Http over net::HttpsClient: each get() runs one request on a private io_context.
// Requests to `api_origin` carry the GitHub API headers and, when set, `token` (GITHUB_TOKEN,
// for the rate limit); a token the API refuses (401) is dropped and the request sent without one.
// Nothing else gets the token: release assets redirect to a CDN, and net strips every
// credential-bearing header on a cross-origin redirect.
class GithubHttp final : public Http {
public:
    // `idle_timeout`: no bytes for this long fails the request (net::Request::idle_timeout).
    GithubHttp(const net::ClientOptions& options,
               std::optional<std::string> token,
               std::string_view api_origin = kGithubApiOrigin,
               std::chrono::milliseconds idle_timeout = std::chrono::seconds{120});
    GithubHttp(const GithubHttp&) = delete;
    GithubHttp& operator=(const GithubHttp&) = delete;
    GithubHttp(GithubHttp&&) = delete;
    GithubHttp& operator=(GithubHttp&&) = delete;
    ~GithubHttp() override;

    [[nodiscard]] std::expected<std::string, Error> get(const std::string& url,
                                                        std::size_t max_bytes) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lol::update
