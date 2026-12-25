#include "lol/net/https_client.hpp"
#include "lol/update/github_http.hpp"

#include "support/net_fakes.hpp"
#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <format>
#include <optional>
#include <string>

namespace {

using lol::test::net::AwaitClose;
using lol::test::net::Close;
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

TEST_CASE("github http: the API is matched by parsed origin, never by text", "[update]") {
    using lol::update::is_api_url;
    using lol::update::kGithubApiOrigin;
    for (const auto* not_api : {"http://api.github.com/x",
                                "https://api.github.com:8443/x",
                                "https://api.github.com.evil.example/x",
                                "https://evil.example/?api.github.com",
                                "not a url"}) {
        INFO(not_api);
        CHECK(!is_api_url(not_api, kGithubApiOrigin));
    }
    // Userinfo host confusion: the host is evil.example whatever precedes the '@'. Built at run
    // time so the public-tree scan does not read the literal as an email address.
    const std::string at = "@";
    for (const auto& confused : {"https://user" + at + "evil.example/api.github.com/x",
                                 "https://api.github.com" + at + "evil.example/x"}) {
        INFO(confused);
        CHECK(!is_api_url(confused, kGithubApiOrigin));
    }
    CHECK(!is_api_url("https://api.github.com/x", "not a url"));
    CHECK(is_api_url("https://api.github.com:443/x", kGithubApiOrigin));
    CHECK(is_api_url("https://api.github.com/x", kGithubApiOrigin));
    CHECK(is_api_url("https://api.github.com/repos/o/lol/releases?per_page=30", kGithubApiOrigin));
}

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
        CHECK(r.error().fix == "wait an hour, or: GITHUB_TOKEN=$(gh auth token) lol update");
    }
    SECTION("errors never show a URL's credentials") {
        const auto cdn = serving(f.ca, http_response(500, "oops"));
        GithubHttp http(f.options, std::nullopt, "https://api.invalid");
        const auto want = std::format("GET {}: HTTP 500", cdn.url("/lol-linux-x86_64.gz"));
        const std::string at = "@"; // built at run time: the public-tree scan reads a@b as email
        // Each redaction rule on its own: query, fragment, userinfo; then a URL net rejects.
        const auto query = http.get(cdn.url("/lol-linux-x86_64.gz?X-Amz-Signature=s3cr3t"), kLimit);
        REQUIRE(!query.has_value());
        CHECK(query.error().message == want);
        const auto fragment = http.get(cdn.url("/lol-linux-x86_64.gz#s3cr3t"), kLimit);
        REQUIRE(!fragment.has_value());
        CHECK(fragment.error().message == want);
        const auto userinfo =
            http.get("https://me:s3cr3t" + at + cdn.url("/lol-linux-x86_64.gz").substr(8), kLimit);
        REQUIRE(!userinfo.has_value());
        CHECK(!userinfo.error().message.contains("s3cr3t"));
        const auto invalid = http.get("//me:s3cr3t" + at + "cdn.invalid/x", kLimit);
        REQUIRE(!invalid.has_value());
        CHECK(!invalid.error().message.contains("s3cr3t"));
    }
    SECTION("a CDN's 404 and 429 are plain statuses, not GitHub API meanings") {
        const auto cdn = serving(f.ca, http_response(429, {}, "x-ratelimit-remaining: 0\r\n"));
        const auto missing = serving(f.ca, http_response(404));
        const auto missing_file = missing.url("/file.gz");
        FakeServer api(
            [&](const Received&) {
                return Script{Send{http_response(302, {}, "Location: " + missing_file + "\r\n")}};
            },
            &f.ca);
        GithubHttp http(f.options, std::nullopt, api.url(""));
        const auto limited = http.get(cdn.url("/file.gz"), kLimit);
        REQUIRE(!limited.has_value());
        CHECK(limited.error().message.ends_with("HTTP 429"));
        const auto redirected = http.get(api.url("/download"), kLimit);
        REQUIRE(!redirected.has_value());
        CHECK(redirected.error().message.ends_with("HTTP 404"));
    }
    SECTION("body over the limit stops reading at once") {
        // The head promises 1 MiB but only 4 KiB ever comes; the server then waits for the
        // client to close. A client that stops at the cap returns at once; one that kept reading
        // would sit until the 10 s idle timeout, so get() must return well before it.
        const FakeServer cdn(
            [](const Received&) {
                return Script{Send{std::format("HTTP/1.1 200 OK\r\nContent-Length: {}\r\n\r\n{}",
                                               kLimit,
                                               std::string(4096, 'x'))},
                              AwaitClose{}};
            },
            &f.ca);
        const auto idle = std::chrono::seconds{10};
        GithubHttp http(f.options, std::nullopt, "https://api.invalid", idle);
        const auto start = std::chrono::steady_clock::now();
        const auto r = http.get(cdn.url("/big"), 1024);
        const auto took = std::chrono::steady_clock::now() - start;
        REQUIRE(!r.has_value());
        CHECK(r.error().message.contains("over 1024 bytes"));
        CHECK(took < idle / 2);
    }
    SECTION("a download that was cut off is no download") {
        const FakeServer cdn(
            [](const Received&) {
                return Script{Send{"HTTP/1.1 200 OK\r\nContent-Length: 1000\r\n\r\nhalf of it"},
                              Close{}};
            },
            &f.ca);
        // The close ends it, not the wait for the bytes that never come.
        const auto idle = std::chrono::seconds{10};
        GithubHttp http(f.options, std::nullopt, "https://api.invalid", idle);
        const auto start = std::chrono::steady_clock::now();
        const auto r = http.get(cdn.url("/file.gz"), kLimit);
        const auto took = std::chrono::steady_clock::now() - start;
        REQUIRE(!r.has_value());
        CHECK(r.error().code == Code::network);
        CHECK(r.error().message.contains("closed by peer"));
        CHECK(took < idle / 2);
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
    CHECK(api_seen[0].header("X-GitHub-Api-Version") == "2022-11-28");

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
    // The direct download carries no GitHub media type either.
    CHECK(cdn_seen[1].header("Accept") != "application/vnd.github+json");
}

TEST_CASE("github http: a GITHUB_TOKEN the API refuses is dropped, not fatal", "[update]") {
    const Fixture f;
    const FakeServer api(
        [](const Received& got) {
            return Script{Send{got.header("Authorization").has_value()
                                   ? http_response(401, R"({"message":"Bad credentials"})")
                                   : http_response(200, "release")}};
        },
        &f.ca);
    GithubHttp http(f.options, std::string{"expired"}, api.url(""));
    const auto first = http.get(api.url("/repos/o/lol/releases/latest"), kLimit);
    REQUIRE(first.has_value());
    CHECK(*first == "release");
    // The next request does not try the dead token again.
    REQUIRE(http.get(api.url("/repos/o/lol/releases"), kLimit).has_value());
    CHECK(api.requests().size() == 3);

    // A 401 from where the API redirected says nothing about the token, which net left behind.
    const auto cdn = serving(f.ca, http_response(401, "{}"));
    const auto cdn_file = cdn.url("/file.gz");
    const FakeServer redirecting(
        [&](const Received& got) {
            return Script{Send{got.target == "/download"
                                   ? http_response(302, {}, "Location: " + cdn_file + "\r\n")
                                   : http_response(200, "release")}};
        },
        &f.ca);
    GithubHttp kept(f.options, std::string{"valid"}, redirecting.url(""));
    const auto download = kept.get(redirecting.url("/download"), kLimit);
    REQUIRE(!download.has_value());
    CHECK(download.error().message.ends_with("HTTP 401"));
    REQUIRE(kept.get(redirecting.url("/repos/o/lol/releases"), kLimit).has_value());
    const auto asked = redirecting.requests();
    REQUIRE(asked.size() == 2);
    CHECK(asked[1].header("Authorization") == "Bearer valid");

    // Without a token a 401 is an error like any other: no second try.
    const auto closed = serving(f.ca, http_response(401, "{}"));
    GithubHttp anonymous(f.options, std::nullopt, closed.url(""));
    const auto refused = anonymous.get(closed.url("/x"), kLimit);
    REQUIRE(!refused.has_value());
    CHECK(refused.error().message.ends_with("HTTP 401"));
    CHECK(closed.requests().size() == 1);
}

TEST_CASE("github http: a 401 to a request that lost the token on the way keeps it", "[update]") {
    const Fixture f;
    std::string back; // the API's own address, known once it listens
    const FakeServer cdn(
        [&](const Received&) {
            return Script{Send{http_response(302, {}, "Location: " + back + "\r\n")}};
        },
        &f.ca);
    const FakeServer api(
        [&](const Received& got) {
            if (got.target == "/download") {
                return Script{Send{http_response(302, {}, "Location: " + cdn.url("/x") + "\r\n")}};
            }
            return Script{Send{got.header("Authorization") == "Bearer valid"
                                   ? http_response(200, "release")
                                   : http_response(401, "{}")}};
        },
        &f.ca);
    back = api.url("/back");
    GithubHttp http(f.options, std::string{"valid"}, api.url(""));
    const auto download = http.get(api.url("/download"), kLimit);
    REQUIRE(!download.has_value());
    CHECK(download.error().message.ends_with("HTTP 401"));
    CHECK(http.get(api.url("/repos/o/lol/releases"), kLimit).has_value());
    CHECK(api.requests().back().header("Authorization") == "Bearer valid");
}
