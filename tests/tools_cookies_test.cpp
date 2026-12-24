#include "lol/tools/web/cookies.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::tools::web;
using namespace std::chrono_literals;

namespace {

UrlParts at(std::string_view url) {
    return split_url(url).value_or(UrlParts{});
}

const auto now0 = Clock::from_time_t(1'800'000'000);

} // namespace

TEST_CASE("Set-Cookie without a name=value pair is rejected", "[tools][web][cookies]") {
    CHECK_FALSE(parse_set_cookie("", at("https://a.example/"), now0));
    CHECK_FALSE(parse_set_cookie("novalue", at("https://a.example/"), now0));
    CHECK_FALSE(parse_set_cookie("=x", at("https://a.example/"), now0));
}

TEST_CASE("a Domain that does not cover the host, or a bare TLD, is rejected",
          "[tools][web][cookies]") {
    CHECK_FALSE(parse_set_cookie("a=1; Domain=other.example", at("https://a.example/"), now0));
    CHECK_FALSE(parse_set_cookie("a=1; Domain=com", at("https://a.example.com/"), now0));
    CHECK_FALSE(parse_set_cookie("a=1; Domain=xample.com", at("https://example.com/"), now0));
}

TEST_CASE("a cookie for a shared suffix never reaches another site under it",
          "[tools][web][cookies]") {
    CookieJar jar;
    jar.store("https://a.co.uk/", {"t=1; Domain=co.uk; Path=/"}, now0);
    jar.store("https://alice.github.io/", {"u=1; Domain=github.io; Path=/"}, now0);
    CHECK(jar.header_for("https://b.co.uk/", now0).empty());
    CHECK(jar.header_for("https://mallory.github.io/", now0).empty());
    CHECK(jar.header_for("https://a.co.uk/", now0) == "t=1");
    CHECK(jar.header_for("https://alice.github.io/", now0) == "u=1");
}

TEST_CASE("Expires and Max-Age past the clock's range are capped at 400 days",
          "[tools][web][cookies]") {
    const auto far = parse_set_cookie(
        "a=1; Expires=Fri, 31 Dec 9999 23:59:59 GMT", at("https://a.example/"), now0);
    REQUIRE(far);
    CHECK(far.value_or(Cookie{}).expires == now0 + std::chrono::days(400));
    const auto huge =
        parse_set_cookie("b=1; Max-Age=9223372036854775807", at("https://a.example/"), now0);
    REQUIRE(huge);
    CHECK(huge.value_or(Cookie{}).expires == now0 + std::chrono::days(400));
    CHECK(parse_http_date("Fri, 31 Dec 9999 23:59:59 GMT").has_value());
}

TEST_CASE("an Expires before the clock's range deletes the cookie", "[tools][web][cookies]") {
    const auto early = parse_http_date("Mon, 01 Jan 1601 00:00:00 GMT");
    REQUIRE(early);
    CHECK(early.value_or(now0) < now0);
    CookieJar jar;
    jar.store("https://a.example/", {"s=1; Path=/"}, now0);
    REQUIRE(jar.header_for("https://a.example/", now0) == "s=1");
    jar.store("https://a.example/", {"s=1; Path=/; Expires=Mon, 01 Jan 1601 00:00:00 GMT"}, now0);
    CHECK(jar.header_for("https://a.example/", now0).empty());
}

TEST_CASE("Set-Cookie attributes are parsed", "[tools][web][cookies]") {
    const auto parsed = parse_set_cookie(
        "sid=\"abc\"; Domain=.Example.com; Path=/app; Secure; HttpOnly; Max-Age=60",
        at("https://www.example.com/app/x"),
        now0);
    REQUIRE(parsed);
    const Cookie c = parsed.value_or(Cookie{});
    CHECK(c.name == "sid");
    CHECK(c.value == "\"abc\"");          // the quotes are the value's (RFC 6265 § 5.2)
    CHECK(c.domain == "www.example.com"); // a Domain never widens a cookie past its host
    CHECK(c.path == "/app");
    CHECK(c.secure);
    CHECK(c.expires == now0 + 60s);

    const auto parsed_d = parse_set_cookie("x=1", at("http://h.example/a/b/c"), now0);
    REQUIRE(parsed_d);
    const Cookie d = parsed_d.value_or(Cookie{});
    CHECK(d.path == "/a/b");
    CHECK_FALSE(d.expires);
}

TEST_CASE("a quoted cookie goes back as it came", "[tools][web][cookies]") {
    // How Python's http.cookies writes a session that holds a comma: without its quotes the server
    // reads another value, and asks for a login again.
    CookieJar jar;
    jar.store("https://a.example/", {R"(session="a\054b.sig"; Path=/)"}, now0);
    CHECK(jar.header_for("https://a.example/", now0) == R"(session="a\054b.sig")");
}

TEST_CASE("HTTP dates parse in the common forms", "[tools][web][cookies]") {
    const auto a = parse_http_date("Wed, 21 Oct 2015 07:28:00 GMT");
    REQUIRE(a);
    CHECK(Clock::to_time_t(a.value_or(Clock::time_point{})) == 1445412480);
    const auto b = parse_http_date("Wednesday, 21-Oct-15 07:28:00 GMT");
    REQUIRE(b);
    CHECK(a == b);
    CHECK_FALSE(parse_http_date("not a date"));
    CHECK_FALSE(parse_http_date("Wed, 32 Oct 2015 07:28:00 GMT"));
}

TEST_CASE("the jar applies host, path and secure rules", "[tools][web][cookies]") {
    CookieJar jar;
    jar.store("https://www.example.com/app/login",
              {"host=1",
               "dom=2; Domain=example.com; Path=/",
               "deep=3; Path=/app/admin",
               "sec=4; Secure; Path=/"},
              now0);
    CHECK(jar.size() == 4);
    CHECK(jar.header_for("https://www.example.com/app/x", now0) == "host=1; dom=2; sec=4");
    CHECK(jar.header_for("https://www.example.com/app/admin/x", now0) ==
          "deep=3; host=1; dom=2; sec=4");
    CHECK(jar.header_for("http://api.example.com/", now0).empty());
    CHECK(jar.header_for("https://example.org/", now0).empty());
    CHECK(jar.header_for("https://www.example.com/application", now0) == "dom=2; sec=4");
}

TEST_CASE("an expired or zero Max-Age cookie deletes the stored one", "[tools][web][cookies]") {
    CookieJar jar;
    jar.store("https://a.example/", {"s=1; Max-Age=10"}, now0);
    CHECK(jar.header_for("https://a.example/", now0) == "s=1");
    const auto later = now0 + 11s; // the clock only moves forward from here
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
            "https://a.example/", {"c" + std::to_string(i) + "=1"}, now0 + std::chrono::seconds(i));
    }
    CHECK(jar.size() == CookieJar::kMaxCookies);
}
