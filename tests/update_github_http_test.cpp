// GCC's -Wnull-dereference fires inside Asio/Beast headers under -fsanitize=thread (see
// tests/net_client_test.cpp); silenced for the includes only.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnull-dereference"
#include "lol/net/https_client.hpp"
#include "lol/update/github_http.hpp"

#include "support/net_fakes.hpp"
#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <string>
#pragma GCC diagnostic pop

namespace {

using lol::test::net::FakeServer;
using lol::test::net::http_response;
using lol::test::net::Received;
using lol::test::net::Script;
using lol::test::net::Send;
using lol::test::net::TestCa;
using lol::update::Code;
using lol::update::GithubHttp;

constexpr std::size_t kLimit = 1U << 20U;

// A TLS server for `ca`, answering every request with `script`.
FakeServer serving(const TestCa& ca, std::string bytes) {
    return FakeServer([bytes = std::move(bytes)](const Received&) { return Script{Send{bytes}}; },
                      &ca);
}

struct Fixture {
    lol::test::TempDir tmp;
    TestCa ca = TestCa::generate();
    lol::net::ClientOptions options{.ca_file = ca.write_ca(tmp.path())};
};

} // namespace

TEST_CASE("github http: API and download failures are update errors", "[update]") {
    Fixture f;
    SECTION("no release yet") {
        const auto api = serving(f.ca, http_response(404, "{}"));
        GithubHttp http(f.options, std::nullopt, api.url(""));
        const auto r = http.get(api.url("/repos/o/lol/releases/latest"), kLimit);
        REQUIRE(!r.has_value());
        CHECK(r.error().code == Code::network);
        CHECK(r.error().message.contains("no published release found"));
    }
    SECTION("rate limited without a token names GITHUB_TOKEN") {
        const auto api = serving(f.ca, http_response(403, "{}", "x-ratelimit-remaining: 0\r\n"));
        GithubHttp http(f.options, std::nullopt, api.url(""));
        const auto r = http.get(api.url("/repos/o/lol/releases/latest"), kLimit);
        REQUIRE(!r.has_value());
        CHECK(r.error().message == "GitHub API rate limit reached");
        CHECK(r.error().fix == "export GITHUB_TOKEN=<token>");
    }
    SECTION("asset server error") {
        const auto cdn = serving(f.ca, http_response(500, "oops"));
        GithubHttp http(f.options, std::nullopt, "https://api.invalid");
        const auto r = http.get(cdn.url("/lol-linux-x86_64.gz"), kLimit);
        REQUIRE(!r.has_value());
        CHECK(r.error().message.ends_with("HTTP 500"));
    }
    SECTION("body over the limit") {
        const auto cdn = serving(f.ca, http_response(200, std::string(4096, 'x')));
        GithubHttp http(f.options, std::nullopt, "https://api.invalid");
        const auto r = http.get(cdn.url("/big"), 1024);
        REQUIRE(!r.has_value());
        CHECK(r.error().message.contains("over 1024 bytes"));
    }
    SECTION("nothing listening") {
        std::string url;
        {
            const auto gone = serving(f.ca, http_response(200));
            url = gone.url("/x");
        }
        GithubHttp http(f.options, std::nullopt, "https://api.invalid");
        const auto r = http.get(url, kLimit);
        REQUIRE(!r.has_value());
        CHECK(r.error().code == Code::network);
    }
}

TEST_CASE("github http: the token goes to the API only, never across a redirect", "[update]") {
    Fixture f;
    const auto cdn = serving(f.ca, http_response(200, "binary bytes"));
    const auto cdn_file = cdn.url("/file.gz");
    FakeServer api(
        [&](const Received& got) {
            if (got.target == "/download") {
                return Script{Send{http_response(302, {}, "Location: " + cdn_file + "\r\n")}};
            }
            return Script{Send{http_response(200, R"({"tag_name":"v0.2.0"})")}};
        },
        &f.ca);
    GithubHttp http(f.options, std::string{"t0k"}, api.url(""));

    const auto release = http.get(api.url("/repos/o/lol/releases/latest"), kLimit);
    REQUIRE(release.has_value());
    CHECK(*release == R"({"tag_name":"v0.2.0"})");
    const auto api_seen = api.requests();
    REQUIRE(api_seen.size() == 1);
    CHECK(api_seen[0].header("Authorization") == "Bearer t0k");
    CHECK(api_seen[0].header("Accept") == "application/vnd.github+json");

    // An API URL that redirects to another origin: net drops the token on the way.
    const auto via_redirect = http.get(api.url("/download"), kLimit);
    REQUIRE(via_redirect.has_value());
    CHECK(*via_redirect == "binary bytes");
    CHECK(api.requests().back().header("Authorization") == "Bearer t0k");

    // A download URL is not the API: no token, no API headers.
    const auto direct = http.get(cdn_file, kLimit);
    REQUIRE(direct.has_value());
    const auto cdn_seen = cdn.requests();
    REQUIRE(cdn_seen.size() == 2);
    for (const auto& seen : cdn_seen) {
        CHECK(!seen.header("Authorization").has_value());
        CHECK(!seen.header("X-GitHub-Api-Version").has_value());
    }
}
