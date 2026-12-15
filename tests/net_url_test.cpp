#include "lol/net/url.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

using lol::net::Code;

TEST_CASE("url: rejects what a connection can't use", "[net][url]") {
    for (const std::string_view bad : {"",
                                       "not a url",
                                       "ftp://h/x",
                                       "https://",
                                       "http://:80/",
                                       "https://h:0/",
                                       "https://h:99999/",
                                       "file:///etc/passwd",
                                       "http://a%0d%0aX-Evil:%201/",
                                       "http://a%20b/",
                                       "http://a%2Fb/"}) {
        INFO(bad);
        auto url = lol::net::parse_url(bad);
        REQUIRE_FALSE(url.has_value());
        CHECK(url.error().code == Code::bad_url);
    }
}

TEST_CASE("url: an error never repeats the URL's credentials", "[net][url]") {
    for (const std::string_view bad : {"http://user:secret@proxy:99999",
                                       "http://user:secret@proxy:nope/x",
                                       "user:secret@proxy:99999",
                                       "http://kb:secret/pr-17@proxy:3128",
                                       "http://kb:sec?ret#x@proxy:nope"}) {
        INFO(bad);
        auto url = lol::net::parse_url(bad);
        REQUIRE_FALSE(url.has_value());
        CHECK(url.error().message.find("secret") == std::string::npos);
        CHECK(url.error().message.find("proxy") == std::string::npos); // no part of the URL
    }
}

TEST_CASE("url: splits scheme, host, port and target", "[net][url]") {
    auto url = lol::net::parse_url("https://api.example.com/v1/models?limit=5#frag");
    REQUIRE(url.has_value());
    CHECK(url->tls);
    CHECK(url->host == "api.example.com");
    CHECK(url->port == 443);
    CHECK(url->target == "/v1/models?limit=5");
    CHECK(url->origin() == "https://api.example.com:443");

    auto plain = lol::net::parse_url("http://127.0.0.1:8080");
    REQUIRE(plain.has_value());
    CHECK_FALSE(plain->tls);
    CHECK(plain->port == 8080);
    CHECK(plain->target == "/");
    CHECK(plain->authority() == "127.0.0.1:8080");

    auto v6 = lol::net::parse_url("http://[::1]:9/x");
    REQUIRE(v6.has_value());
    CHECK(v6->host == "::1");
    CHECK(v6->authority() == "[::1]:9");

    auto auth = lol::net::parse_url("http://us%40er:p%3Ass@proxy:3128");
    REQUIRE(auth.has_value());
    CHECK(auth->userinfo == "us@er:p:ss");

    auto upper = lol::net::parse_url("https://API.Example.COM/X");
    REQUIRE(upper.has_value());
    CHECK(upper->host == "api.example.com"); // one origin, one pool key
    CHECK(upper->target == "/X");            // paths stay case-sensitive
}

TEST_CASE("url: join_url handles base paths and /v1", "[net][url]") {
    struct Case {
        Case(std::string_view b, std::string_view p, std::string_view w)
            : base(b), path(p), want(w) {}

        std::string_view base;
        std::string_view path;
        std::string_view want;
    };

    for (const auto& c : {
             Case{"https://api.x.com/v1",
                  "/chat/completions",
                  "https://api.x.com/v1/chat/completions"},
             Case{"https://api.x.com/v1/",
                  "/chat/completions",
                  "https://api.x.com/v1/chat/completions"},
             Case{"https://api.x.com", "/v1/messages", "https://api.x.com/v1/messages"},
             Case{"https://api.x.com/", "/v1/messages", "https://api.x.com/v1/messages"},
             Case{"https://api.x.com/v1", "/v1/messages", "https://api.x.com/v1/messages"},
             Case{"https://r.x.com/api/v1", "/models", "https://r.x.com/api/v1/models"},
             Case{"https://h/x?api-version=1", "/m?a=b", "https://h/x/m?api-version=1&a=b"},
             Case{"http://localhost:8000/v1#f", "/responses", "http://localhost:8000/v1/responses"},
             Case{"https://api.x.com/v10", "/v1/m", "https://api.x.com/v10/v1/m"},
         }) {
        INFO(c.base << " + " << c.path);
        auto joined = lol::net::join_url(c.base, c.path);
        REQUIRE(joined.has_value());
        CHECK(*joined == c.want);
    }
    CHECK_FALSE(lol::net::join_url("https://h", "relative").has_value());
    CHECK_FALSE(lol::net::join_url("ftp://h", "/x").has_value());
    CHECK_FALSE(lol::net::join_url("::", "/x").has_value());
    for (const std::string_view bad : {"/%", "/m?q=%", "/a%zz", "/m#frag"}) {
        INFO(bad);
        auto joined = lol::net::join_url("https://h/v1", bad); // an error, never a throw
        REQUIRE_FALSE(joined.has_value());
        CHECK(joined.error().code == Code::bad_url);
    }
}

TEST_CASE("url: resolve_url follows Location semantics", "[net][url]") {
    struct Case {
        Case(std::string_view b, std::string_view r, std::string_view w)
            : base(b), ref(r), want(w) {}

        std::string_view base;
        std::string_view ref;
        std::string_view want;
    };

    for (const auto& c : {
             Case{"https://a.com/x/y", "/z", "https://a.com/z"},
             Case{"https://a.com/x/y", "z", "https://a.com/x/z"},
             Case{"https://a.com/x/y", "../q?k=v", "https://a.com/q?k=v"},
             Case{"https://a.com/x", "https://b.com/r#frag", "https://b.com/r"},
             Case{"https://a.com/x", "//c.com/p", "https://c.com/p"},
         }) {
        INFO(c.base << " -> " << c.ref);
        auto out = lol::net::resolve_url(c.base, c.ref);
        REQUIRE(out.has_value());
        CHECK(*out == c.want);
    }
    CHECK_FALSE(lol::net::resolve_url("https://a.com/", "http://[bad").has_value());
}

TEST_CASE("url: is_ip_literal", "[net][url]") {
    CHECK(lol::net::is_ip_literal("127.0.0.1"));
    CHECK(lol::net::is_ip_literal("::1"));
    CHECK_FALSE(lol::net::is_ip_literal("localhost"));
    CHECK_FALSE(lol::net::is_ip_literal("[::1]"));
}
