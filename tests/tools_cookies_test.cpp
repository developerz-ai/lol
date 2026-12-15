#include "lol/tools/web/cookies.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::tools::web;
using namespace std::chrono_literals;

namespace {

UrlParts at(std::string_view url) {
    return split_url(url).value();
}

const auto kNow = Clock::from_time_t(1'800'000'000);

} // namespace

TEST_CASE("Set-Cookie without a name=value pair is rejected", "[tools][web][cookies]") {
    CHECK_FALSE(parse_set_cookie("", at("https://a.example/"), kNow));
    CHECK_FALSE(parse_set_cookie("novalue", at("https://a.example/"), kNow));
    CHECK_FALSE(parse_set_cookie("=x", at("https://a.example/"), kNow));
}

TEST_CASE("a Domain that does not cover the host, or a bare TLD, is rejected",
          "[tools][web][cookies]") {
    CHECK_FALSE(parse_set_cookie("a=1; Domain=other.example", at("https://a.example/"), kNow));
    CHECK_FALSE(parse_set_cookie("a=1; Domain=com", at("https://a.example.com/"), kNow));
    CHECK_FALSE(parse_set_cookie("a=1; Domain=xample.com", at("https://example.com/"), kNow));
}

TEST_CASE("Set-Cookie attributes are parsed", "[tools][web][cookies]") {
    const auto c = parse_set_cookie(
        "sid=\"abc\"; Domain=.Example.com; Path=/app; Secure; HttpOnly; Max-Age=60",
        at("https://www.example.com/app/x"),
        kNow);
    REQUIRE(c);
    CHECK(c->name == "sid");
    CHECK(c->value == "abc");
    CHECK(c->domain == "example.com");
    CHECK_FALSE(c->host_only);
    CHECK(c->path == "/app");
    CHECK(c->secure);
    CHECK(c->expires == kNow + 60s);

    const auto d = parse_set_cookie("x=1", at("http://h.example/a/b/c"), kNow);
    REQUIRE(d);
    CHECK(d->host_only);
    CHECK(d->path == "/a/b");
    CHECK_FALSE(d->expires);
}

TEST_CASE("HTTP dates parse in the common forms", "[tools][web][cookies]") {
    const auto a = parse_http_date("Wed, 21 Oct 2015 07:28:00 GMT");
    REQUIRE(a);
    CHECK(Clock::to_time_t(*a) == 1445412480);
    const auto b = parse_http_date("Wednesday, 21-Oct-15 07:28:00 GMT");
    REQUIRE(b);
    CHECK(*a == *b);
    CHECK_FALSE(parse_http_date("not a date"));
    CHECK_FALSE(parse_http_date("Wed, 32 Oct 2015 07:28:00 GMT"));
}

TEST_CASE("the jar applies host, domain, path and secure rules", "[tools][web][cookies]") {
    CookieJar jar;
    jar.store("https://www.example.com/app/login",
              {"host=1",
               "dom=2; Domain=example.com; Path=/",
               "deep=3; Path=/app/admin",
               "sec=4; Secure; Path=/"},
              kNow);
    CHECK(jar.size() == 4);
    CHECK(jar.header_for("https://www.example.com/app/x", kNow) == "host=1; dom=2; sec=4");
    CHECK(jar.header_for("https://www.example.com/app/admin/x", kNow) ==
          "deep=3; host=1; dom=2; sec=4");
    CHECK(jar.header_for("http://api.example.com/", kNow) == "dom=2");
    CHECK(jar.header_for("https://example.org/", kNow).empty());
    CHECK(jar.header_for("https://www.example.com/application", kNow) == "dom=2; sec=4");
}

TEST_CASE("an expired or zero Max-Age cookie deletes the stored one", "[tools][web][cookies]") {
    CookieJar jar;
    jar.store("https://a.example/", {"s=1; Max-Age=10"}, kNow);
    CHECK(jar.header_for("https://a.example/", kNow) == "s=1");
    const auto later = kNow + 11s; // the clock only moves forward from here
    CHECK(jar.header_for("https://a.example/", later).empty());
    jar.store("https://a.example/", {"t=1"}, later);
    jar.store("https://a.example/", {"t=1; Max-Age=0"}, later);
    CHECK(jar.header_for("https://a.example/", later).empty());
    jar.store("https://a.example/", {"u=1", "u=2"}, later);
    CHECK(jar.header_for("https://a.example/", later) == "u=2");
}

TEST_CASE("the jar is bounded", "[tools][web][cookies]") {
    CookieJar jar;
    for (std::size_t i = 0; i < CookieJar::kMaxCookies + 50; ++i) {
        jar.store(
            "https://a.example/", {"c" + std::to_string(i) + "=1"}, kNow + std::chrono::seconds(i));
    }
    CHECK(jar.size() == CookieJar::kMaxCookies);
}
