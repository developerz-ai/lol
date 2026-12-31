#include "lol/net/ca.hpp"
#include "lol/net/proxy.hpp"

#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>

using lol::net::CaSource;
using lol::net::Code;
using lol::net::ProxyConfig;

namespace {

lol::net::EnvLookup env_of(std::map<std::string, std::string> vars) {
    return [vars = std::move(vars)](const char* name) -> const char* {
        const auto it = vars.find(name);
        return it == vars.end() ? nullptr : it->second.c_str();
    };
}

lol::net::Url url(const char* text) {
    auto parsed = lol::net::parse_url(text);
    REQUIRE(parsed.has_value());
    return *parsed;
}

} // namespace

TEST_CASE("proxy: a bad proxy URL is an error, never a silent bypass", "[net][proxy]") {
    const ProxyConfig config{.https = "http://[broken", .http = {}, .no_proxy = {}};
    auto proxy = lol::net::proxy_for(config, url("https://api.x.com/"));
    REQUIRE_FALSE(proxy.has_value());
    CHECK(proxy.error().code == Code::proxy);
    CHECK_FALSE(proxy.error().fix.empty());
}

TEST_CASE("proxy: https:// proxies are refused with a fix", "[net][proxy]") {
    const ProxyConfig config{.https = "https://proxy:443", .http = {}, .no_proxy = {}};
    auto proxy = lol::net::proxy_for(config, url("https://api.x.com/"));
    REQUIRE_FALSE(proxy.has_value());
    CHECK(proxy.error().code == Code::proxy);
}

TEST_CASE("proxy: from_env reads upper case first, then lower", "[net][proxy]") {
    const auto config = ProxyConfig::from_env(env_of({{"HTTPS_PROXY", "http://up:1"},
                                                      {"https_proxy", "http://low:1"},
                                                      {"http_proxy", "http://plain:2"},
                                                      {"no_proxy", "localhost"}}));
    CHECK(config.https == "http://up:1");
    CHECK(config.http == "http://plain:2");
    CHECK(config.no_proxy == "localhost");
    CHECK(ProxyConfig::from_env(env_of({{"HTTPS_PROXY", ""}})).https.empty());
}

TEST_CASE("proxy: picks the proxy by scheme and honours NO_PROXY", "[net][proxy]") {
    const ProxyConfig config{
        .https = "corp:3128", .http = "http://web:8080", .no_proxy = "internal.x"};
    auto https = lol::net::proxy_for(config, url("https://api.x.com/"));
    REQUIRE(https.has_value());
    REQUIRE(https->has_value());
    CHECK(https->value_or(lol::net::Url{}).authority() == "corp:3128"); // scheme-less, like curl

    auto http = lol::net::proxy_for(config, url("http://api.x.com/"));
    REQUIRE(http.has_value());
    REQUIRE(http->has_value());
    CHECK(http->value_or(lol::net::Url{}).authority() == "web:8080");

    auto bypass = lol::net::proxy_for(config, url("https://a.internal.x/"));
    REQUIRE(bypass.has_value());
    CHECK_FALSE(bypass->has_value());

    auto direct = lol::net::proxy_for(ProxyConfig{}, url("https://api.x.com/"));
    REQUIRE(direct.has_value());
    CHECK_FALSE(direct->has_value());
}

TEST_CASE("proxy: this machine is reached directly, whatever NO_PROXY says", "[net][proxy]") {
    const ProxyConfig config{.https = "corp:3128", .http = "http://corp:3128", .no_proxy = {}};
    for (const auto* local : {"http://localhost:11434/v1",
                              "http://LocalHost:8080/",
                              "http://localhost.:8080/",
                              "http://llm.localhost/",
                              "https://127.0.0.1:8443/",
                              "http://127.8.0.1/",
                              "http://[::1]:1234/",
                              "http://[::ffff:127.0.0.1]:1234/",
                              "http://0.0.0.0:11434/"}) {
        INFO(local);
        const auto proxy = lol::net::proxy_for(config, url(local));
        REQUIRE(proxy.has_value());
        CHECK_FALSE(proxy->has_value());
    }
    for (const auto* elsewhere : {"http://192.168.1.7:11434/",
                                  "http://notlocalhost/",
                                  "http://localhost.example.com/",
                                  "http://127.0.0.1.example.com/",
                                  "http://[::ffff:10.0.0.1]/"}) {
        INFO(elsewhere);
        const auto proxy = lol::net::proxy_for(config, url(elsewhere));
        REQUIRE(proxy.has_value());
        CHECK(proxy->has_value());
    }
}

TEST_CASE("proxy: NO_PROXY matching", "[net][proxy]") {
    struct Case {
        Case(const char* n, const char* h, std::uint16_t p, bool m)
            : no_proxy(n), host(h), port(p), match(m) {}

        const char* no_proxy;
        const char* host;
        std::uint16_t port;
        bool match;
    };

    for (const auto& c : {
             Case{"", "a.com", 443, false},
             Case{"*", "a.com", 443, true},
             Case{"a.com", "a.com", 443, true},
             Case{"a.com", "x.a.com", 443, true},
             Case{".a.com", "x.a.com", 443, true},
             Case{".a.com", "a.com", 443, true},
             Case{"a.com", "ba.com", 443, false},
             Case{"A.COM", "a.com", 443, true},
             Case{"b.com, a.com", "a.com", 443, true},
             Case{"b.com,,a.com", "a.com", 443, true},
             Case{"a.com:8443", "a.com", 443, false},
             Case{"a.com:8443", "a.com", 8443, true},
             Case{"a.com:nope", "a.com", 443, false},
             Case{"127.0.0.1", "127.0.0.1", 80, true},
             Case{"127.0.0.1", "127.0.0.2", 80, false},
             Case{"0.0.1", "127.0.0.1", 80, false}, // IPs never suffix-match
             Case{"::1", "::1", 80, true},
             Case{"[::1]", "::1", 80, true},
             Case{"[::1]:80", "::1", 80, true},
             Case{"[::1]:81", "::1", 80, false},
             Case{"[0:0:0:0:0:0:0:1]", "::1", 80, true}, // compared as addresses, not text
             Case{"0:0::1", "::1", 80, true},
             Case{"::2", "::1", 80, false},
             Case{"localhost", "localhost", 80, true},
         }) {
        INFO(c.no_proxy << " vs " << c.host << ":" << c.port);
        CHECK(lol::net::no_proxy_matches(c.no_proxy, c.host, c.port) == c.match);
    }
}

TEST_CASE("ca: probe order for a static OpenSSL", "[net][ca]") {
    std::set<std::string> files;
    std::set<std::string> dirs;
    const lol::net::PathProbe probe = [&](const std::string& path, bool dir) {
        return dir ? dirs.contains(path) : files.contains(path);
    };

    SECTION("nothing found falls back to OpenSSL defaults") {
        CHECK_FALSE(lol::net::find_ca_bundle("", env_of({}), probe).has_value());
    }
    SECTION("configured ca_file wins even when missing, so loading fails loudly") {
        files = {"/etc/ssl/certs/ca-certificates.crt"};
        CHECK(lol::net::find_ca_bundle(
                  "/my/ca.pem", env_of({{"SSL_CERT_FILE", "/env.pem"}}), probe) ==
              CaSource{.kind = CaSource::Kind::file, .path = "/my/ca.pem"});
    }
    SECTION("SSL_CERT_FILE, then SSL_CERT_DIR") {
        files = {"/env.pem", "/etc/ssl/cert.pem"};
        dirs = {"/env.d"};
        CHECK(lol::net::find_ca_bundle(
                  "", env_of({{"SSL_CERT_FILE", "/env.pem"}, {"SSL_CERT_DIR", "/env.d"}}), probe) ==
              CaSource{.kind = CaSource::Kind::file, .path = "/env.pem"});
        CHECK(lol::net::find_ca_bundle("", env_of({{"SSL_CERT_DIR", "/env.d"}}), probe) ==
              CaSource{.kind = CaSource::Kind::dir, .path = "/env.d"});
    }
    SECTION(
        "what the environment names and is not there is not replaced, so loading fails loudly") {
        files = {"/etc/ssl/cert.pem"};
        dirs = {"/env.d"};
        CHECK(lol::net::find_ca_bundle("", env_of({{"SSL_CERT_FILE", "/gone.pem"}}), probe) ==
              CaSource{.kind = CaSource::Kind::file, .path = "/gone.pem"});
        // As curl has it: the directory does not make up for the file.
        CHECK(lol::net::find_ca_bundle(
                  "",
                  env_of({{"SSL_CERT_FILE", "/gone.pem"}, {"SSL_CERT_DIR", "/env.d"}}),
                  probe) == CaSource{.kind = CaSource::Kind::file, .path = "/gone.pem"});
        CHECK(lol::net::find_ca_bundle("", env_of({{"SSL_CERT_DIR", "/gone.d:/off.d"}}), probe) ==
              CaSource{.kind = CaSource::Kind::dir, .path = "/gone.d:/off.d"});
    }
    SECTION("an empty variable is one that is not set") {
        files = {"/etc/ssl/cert.pem"};
        CHECK(lol::net::find_ca_bundle(
                  "", env_of({{"SSL_CERT_FILE", ""}, {"SSL_CERT_DIR", ""}}), probe) ==
              CaSource{.kind = CaSource::Kind::file, .path = "/etc/ssl/cert.pem"});
    }
    SECTION("SSL_CERT_DIR is a ':'-separated list; the directories that exist are kept") {
        files = {"/etc/ssl/cert.pem"};
        dirs = {"/etc/ssl/certs", "/opt/corp/ca"};
        CHECK(lol::net::find_ca_bundle(
                  "", env_of({{"SSL_CERT_DIR", "/etc/ssl/certs:/gone.d::/opt/corp/ca"}}), probe) ==
              CaSource{.kind = CaSource::Kind::dir, .path = "/etc/ssl/certs:/opt/corp/ca"});
    }
    SECTION("distro bundles in order: Debian before Fedora before Alpine") {
        files = {"/etc/ssl/cert.pem",
                 "/etc/pki/tls/certs/ca-bundle.crt",
                 "/etc/ssl/certs/ca-certificates.crt"};
        CHECK(lol::net::find_ca_bundle("", env_of({}), probe) ==
              CaSource{.kind = CaSource::Kind::file, .path = "/etc/ssl/certs/ca-certificates.crt"});
        files.erase("/etc/ssl/certs/ca-certificates.crt");
        CHECK(lol::net::find_ca_bundle("", env_of({}), probe) ==
              CaSource{.kind = CaSource::Kind::file, .path = "/etc/pki/tls/certs/ca-bundle.crt"});
    }
}

TEST_CASE("proxy: ALL_PROXY stands in for an unset scheme variable", "[net][proxy]") {
    const auto config = ProxyConfig::from_env(
        env_of({{"ALL_PROXY", "http://all:1"}, {"HTTP_PROXY", "http://web:2"}}));
    CHECK(config.https == "http://all:1");
    CHECK(config.http == "http://web:2");
    CHECK(ProxyConfig::from_env(env_of({{"all_proxy", "http://low:3"}})).http == "http://low:3");
}

TEST_CASE("proxy: NO_PROXY networks in CIDR form", "[net][proxy]") {
    using lol::net::no_proxy_matches;
    CHECK(no_proxy_matches("10.0.0.0/8", "10.20.30.40", 443));
    CHECK_FALSE(no_proxy_matches("10.0.0.0/8", "11.0.0.1", 443));
    CHECK(no_proxy_matches("example.com, 192.168.1.0/24", "192.168.1.255", 80));
    CHECK_FALSE(no_proxy_matches("192.168.1.0/24", "192.168.2.1", 80));
    CHECK(no_proxy_matches("fd00::/8", "fd12::1", 443));
    CHECK_FALSE(no_proxy_matches("fd00::/8", "fe80::1", 443));
    CHECK(no_proxy_matches("0.0.0.0/0", "8.8.8.8", 443));
    CHECK_FALSE(no_proxy_matches("10.0.0.0/33", "10.0.0.1", 443));   // not a network
    CHECK_FALSE(no_proxy_matches("10.0.0.0/8", "ten.example", 443)); // names never match a range
}

TEST_CASE("ca: the certificate directory is the first that holds hash-named files", "[net][ca]") {
    std::set<std::string> hashed;
    const auto probe = [&](const std::string& dir) { return hashed.contains(dir); };
    CHECK_FALSE(lol::net::find_ca_dir(probe).has_value());
    hashed = {"/etc/pki/ca-trust/extracted/pem/directory-hash"};
    CHECK(lol::net::find_ca_dir(probe) == "/etc/pki/ca-trust/extracted/pem/directory-hash");
    hashed.insert("/etc/ssl/certs");
    CHECK(lol::net::find_ca_dir(probe) == "/etc/ssl/certs");
}

TEST_CASE("ca: a directory holds hashed certificates only when a file is named by hash",
          "[net][ca]") {
    const lol::test::TempDir dir;
    CHECK_FALSE(lol::net::holds_hashed_certificates(dir.path() / "missing"));
    for (const char* other : {"ca-certificates.crt", "0a1b2c3d.r0", "0a1b2c3.0", "0a1b2c3x.0"}) {
        std::ofstream(dir.path() / other) << "x";
    }
    CHECK_FALSE(lol::net::holds_hashed_certificates(dir.path()));
    std::ofstream(dir.path() / "0a1b2c3d.0") << "x";
    CHECK(lol::net::holds_hashed_certificates(dir.path()));
}

TEST_CASE("ca: the environment names what to trust only with a value", "[net][ca]") {
    CHECK_FALSE(lol::net::names_ca(env_of({})));
    CHECK_FALSE(lol::net::names_ca(env_of({{"SSL_CERT_FILE", ""}})));
    CHECK(lol::net::names_ca(env_of({{"SSL_CERT_FILE", "/ca.pem"}})));
    CHECK(lol::net::names_ca(env_of({{"SSL_CERT_DIR", "/ca.d"}})));
}
