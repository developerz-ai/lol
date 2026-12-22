// Which hosts a line of code names. Seen: a rates service that did not answer, replaced by a public
// one in four runs of seven, and no report said so.
#include "lol/guards/hosts.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

using namespace lol::guards;

namespace {

using Hosts = std::vector<std::string>;

struct Line {
    std::string_view file;
    std::string_view text;
    Hosts hosts{};
};

} // namespace

TEST_CASE("hosts: what the code calls, in URLs and in constants named for a host", "[guards]") {
    for (const auto& l : std::vector<Line>{
             {"rates.py",
              R"(    r = urlopen(f"https://open-rates.api/v6/latest/{currency}", timeout=2))",
              {"open-rates.api"}},
             {"a.ts",
              "const ws = new WebSocket(`wss://Live.Acme.com:8443/${id}`);",
              {"live.acme.com"}},
             {"a.ts", "fetch('https://user:secret@api.example.com/x', o)", {"api.example.com"}},
             {"a.ts",
              "fetch('https://john.doe:se;c(r)et,1"
              "@api.acme.com/x')",
              {"api.acme.com"}},
             // Whatever stands before the `@` is a name and a password.
             {"a.ts",
              "fetch('https://tok.en;8f3a"
              "@api.acme.com/x')",
              {"api.acme.com"}},
             {"a.ts",
              "fetch('https://tok.en;8f3a"
              "@localhost/x')"},
             {".env",
              "HOOK=https://tok.en;8f3a"
              "@hooks.acme.com/in",
              {"hooks.acme.com"}},
             {"a.ts", "fetch('https://[2606:4700::1111]/x')", {"2606:4700::1111"}},
             {"a.ts",
              "fetch('https://me:pw"
              "@[2606:4700::ABCD]:8443/x')",
              {"2606:4700::abcd"}},
             {"a.ts", "fetch('https://[not:an:address]/x')"},
             {"a.go",
              R"(	a, b := "http://a.acme.com", "http://b.acme.com")",
              {"a.acme.com", "b.acme.com"}},
             {"a.py", R"(url = f"https://api.acme.com{path}")", {"api.acme.com"}},
             {"a.py", R"(RATES_HOST = "rates.acme.com")", {"rates.acme.com"}},
             {"a.rb", R"(config.server = 'eu.acme.co.uk:443')", {"eu.acme.co.uk"}},
             {".env", "RATES_URL=https://rates.acme.com/v1", {"rates.acme.com"}},
             {"deploy.sh", "curl -s https://hooks.acme.com/in  # tell them", {"hooks.acme.com"}},
             {"config.yaml", "  host: rates.acme.com", {"rates.acme.com"}},
             {"config.json", R"(  "url": "https://rates.acme.com",)", {"rates.acme.com"}},
             {"page.html",
              R"(<script src="https://cdn.acme.com/chart.js"></script>)",
              {"cdn.acme.com"}},
             {"theme.css", "@import url(https://fonts.acme.com/a.css);", {"fonts.acme.com"}},
             {"theme.css",
              "@import url(https://fonts.acme.com);@import url(https://cdn.acme.com);",
              {"fonts.acme.com", "cdn.acme.com"}},
             {"query.sql", "select http_get('https://api.acme.com')", {"api.acme.com"}}}) {
        INFO(l.file << ": " << l.text);
        CHECK(hosts_in(l.file, l.text) == l.hosts);
    }
}

TEST_CASE("hosts: a comment, prose and a file that is no code name none", "[guards]") {
    for (const auto& l : std::vector<Line>{
             {"a.py", "# see https://docs.acme.com/api"},
             {"a.py", "x = 1  # from https://docs.acme.com"},
             {"a.py", R"("""Reads https://docs.acme.com.""")"},
             {"a.py", "    Don't call https://docs.acme.com twice."},
             {"a.ts", "// https://docs.acme.com"},
             {"a.ts", "go(); // https://docs.acme.com"},
             {"a.ts", " * @see https://docs.acme.com"},
             {"a.cpp", "/* https://docs.acme.com */"},
             {"a.sql", "-- https://docs.acme.com"},
             {"a.html", "<!-- https://docs.acme.com -->"},
             {"a.yaml", "# https://docs.acme.com"},
             // Only known at run time.
             {"a.py", R"(url = f"https://{host}/v1")"},
             {"a.py", R"(url = f"https://eu.{zone}.acme.com/v1")"},
             {"a.ts", "const url = `https://${region}.acme.com`;"},
             {"a.py", R"(url = "https://" + host)"},
             // No host at all.
             {"a.py", R"(server = "app.main")"},
             {"a.py", R"(SERVER_FILE = "server.py")"},
             {"a.py", R"(log = getLogger("acme.com"))"},
             {"a.py", R"(host = "backend")"},
             // Docs, licences, lockfiles, manifests, tests.
             {"README.md", "Rates come from https://rates.acme.com"},
             {"LICENSE", "https://www.apache.org/licenses/"},
             {"package-lock.json", R"("resolved": "https://registry.npmjs.org/a.tgz")"},
             {"Cargo.toml", R"(repository = "https://github.com/acme/a")"},
             {"requirements.txt", "--index-url https://pypi.acme.com"},
             {"tests/test_rates.py", R"(m.assert_called_with("https://rates.acme.com"))"},
             {"web/fixtures/a.json", R"({"url":"https://rates.acme.com"})"},
             {"web/app.min.js", R"(a("https://rates.acme.com"))"}}) {
        INFO(l.file << ": " << l.text);
        CHECK(hosts_in(l.file, l.text) == l.hosts);
    }
}

TEST_CASE("hosts: this machine, private networks and names set aside are no strangers",
          "[guards]") {
    for (const std::string_view host : {"localhost",
                                        "api.localhost",
                                        "127.0.0.1",
                                        "0.0.0.0",
                                        "10.1.2.3",
                                        "172.20.0.1",
                                        "192.168.1.4",
                                        "169.254.169.254",
                                        "100.100.1.1",
                                        "192.0.2.1",
                                        "198.51.100.7",
                                        "203.0.113.9",
                                        "example.com",
                                        "api.example.org",
                                        "rates.internal",
                                        "nas.local",
                                        "a.test",
                                        "rates.internal.example.invalid",
                                        "www.w3.org",
                                        "schemas.android.com",
                                        "::1",
                                        "fe80::1",
                                        "fd12:3456::1",
                                        "2001:db8::7",
                                        "::ffff:10.0.0.1",
                                        "backend"}) {
        INFO(host);
        CHECK(no_stranger(host));
    }
    for (const std::string_view host : {"open-rates.api",
                                        "8.8.8.8",
                                        "2606:4700::1111",
                                        "::ffff:8.8.8.8",
                                        "172.40.0.1",
                                        "myexample.com",
                                        "example.com.acme.org",
                                        "localhost.acme.com",
                                        "api.internal.acme.com"}) {
        INFO(host);
        CHECK_FALSE(no_stranger(host));
    }
}

TEST_CASE("hosts: a diff's new hosts, each once, and those it no longer names", "[guards]") {
    HostScanner scanner;
    for (const std::string_view line : {"diff --git a/rates.py b/rates.py",
                                        "--- a/rates.py",
                                        "+++ b/rates.py",
                                        "@@ -3,2 +3,3 @@",
                                        R"(-    a = get("http://rates.internal/v1"))",
                                        R"(-    b = get("http://kept.acme.com/v1"))",
                                        R"(+    a = get("https://open-rates.api/v6"))",
                                        R"(+    b = get("http://kept.acme.com/v2"))",
                                        R"(+    c = get("https://open-rates.api/v7"))",
                                        "diff --git a/README.md b/README.md",
                                        "--- a/README.md",
                                        "+++ b/README.md",
                                        "@@ -1 +1 @@",
                                        "-http://old.acme.com",
                                        "+https://docs.acme.com"}) {
        scanner.line(line);
    }
    const auto change = scanner.finish();
    REQUIRE(change.added.size() == 2);
    CHECK(change.added[0].host == "open-rates.api");
    CHECK(change.added[0].file == "rates.py");
    CHECK(change.added[0].line == 3);
    CHECK(change.added[1].host == "kept.acme.com");
    REQUIRE(change.removed.size() == 1);
    CHECK(change.removed[0].host == "rates.internal");
    CHECK(change.removed[0].file == "rates.py");
}
