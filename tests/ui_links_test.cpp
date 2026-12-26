#include "lol/ui/links.hpp"
#include "lol/ui/screen.hpp"
#include "lol/ui/text.hpp"

#include "support/temp_dir.hpp"
#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <map>
#include <string>
#include <vector>

using namespace lol::ui;
using Env = std::map<std::string, std::string>;
using Clickable = std::vector<std::pair<std::string, std::string>>;

namespace {

LinkSupport support(const Env& env) {
    return link_support([&env](const char* name) {
        const auto it = env.find(name);
        return it == env.end() ? nullptr : it->second.c_str();
    });
}

// What of `line` a terminal could click on.
Clickable clickable(const Links& links, std::string_view line) {
    test::Vt vt{4, 400};
    vt.feed(links.linked(line));
    REQUIRE(vt.row(0) == text::strip_ansi(line)); // and it reads the same
    return vt.links();
}

constexpr LinkSupport kAll{.urls = true, .files = true, .lines = true};

} // namespace

TEST_CASE("ui links: a terminal nobody knows gets none, and its text byte for byte", "[ui]") {
    for (const Env& env : {Env{},
                           Env{{"TERM", "dumb"}, {"TERM_PROGRAM", "WezTerm"}},
                           Env{{"TERM", "xterm-256color"}},
                           Env{{"TERM", "xterm-256color"}, {"TERM_PROGRAM", "Apple_Terminal"}},
                           Env{{"TERM", "xterm-256color"}, {"VTE_VERSION", "4803"}},
                           Env{{"TERM", "xterm-256color"},
                               {"TERM_PROGRAM", "iTerm.app"},
                               {"TERM_PROGRAM_VERSION", "3.0.15"}},
                           // Inside another program: what it inherited says nothing.
                           Env{{"TERM", "screen.xterm-256color"}, {"TERM_PROGRAM", "WezTerm"}},
                           Env{{"TERM", "tmux-256color"},
                               {"TMUX", "/tmp/tmux/0"},
                               {"TERM_PROGRAM", "tmux"},
                               {"TERM_PROGRAM_VERSION", "3.3a"}}}) {
        CHECK(support(env) == LinkSupport{});
    }
    Links none{LinkSupport{}, "."};
    none.learn("#12", "https://github.com/acme/shop/pull/12");
    const std::string line =
        "\x1b[32m✓\x1b[39m PR #12 https://github.com/acme/shop/pull/12 a.cpp:1";
    CHECK(none.linked(line) == line);
}

TEST_CASE("ui links: the terminals that take them", "[ui]") {
    CHECK(support({{"TERM", "xterm-kitty"}}) == kAll);
    const LinkSupport no_lines{.urls = true, .files = true};
    for (const Env& env : {Env{{"TERM", "alacritty"}},
                           Env{{"TERM", "xterm-ghostty"}},
                           Env{{"TERM", "xterm-256color"}, {"VTE_VERSION", "7600"}},
                           Env{{"TERM", "xterm-256color"}, {"KONSOLE_VERSION", "240202"}},
                           Env{{"TERM", "xterm-256color"},
                               {"TERM_PROGRAM", "iTerm.app"},
                               {"TERM_PROGRAM_VERSION", "3.5.10"}},
                           Env{{"TERM", "tmux-256color"},
                               {"TMUX", "/tmp/tmux/0"},
                               {"TERM_PROGRAM", "tmux"},
                               {"TERM_PROGRAM_VERSION", "3.4"}}}) {
        CHECK(support(env) == no_lines);
    }
    // Its files are not this machine's; and an editor finds `path:line` better than lol.
    const LinkSupport urls{.urls = true};
    CHECK(support({{"TERM", "xterm-kitty"}, {"SSH_CONNECTION", "10.0.0.1 1 10.0.0.2 22"}}) == urls);
    CHECK(support({{"TERM", "xterm-256color"}, {"WT_SESSION", "x"}, {"WSL_DISTRO_NAME", "u"}}) ==
          urls);
    CHECK(support({{"TERM", "xterm-256color"}, {"TERM_PROGRAM", "vscode"}}) == urls);
}

TEST_CASE("ui links: the terminals that cut their rows when they become narrower", "[ui]") {
    const auto wraps = [](const Env& env) {
        return wraps_anew([&env](const char* name) -> const char* {
            const auto at = env.find(name);
            return at == env.end() ? nullptr : at->second.c_str();
        });
    };
    CHECK(wraps({}));
    CHECK(wraps({{"TERM", "xterm-256color"}})); // many go by that name, and most wrap
    CHECK_FALSE(wraps({{"TERM", "xterm-256color"}, {"XTERM_VERSION", "XTerm(390)"}}));
    CHECK_FALSE(wraps({{"TERM", "linux"}}));
    CHECK_FALSE(wraps({{"TERM", "screen-256color"}, {"STY", "1.a"}}));
    // tmux wraps them itself; and a terminal started from an xterm is none.
    CHECK(wraps({{"TERM", "screen-256color"}, {"TMUX", "/tmp/t"}, {"XTERM_VERSION", "XTerm"}}));
    for (const Env& other : {Env{{"TERM", "xterm-256color"}, {"TERM_PROGRAM", "vscode"}},
                             Env{{"TERM", "xterm-kitty"}},
                             Env{{"TERM", "xterm-ghostty"}},
                             Env{{"TERM", "foot"}},
                             Env{{"TERM", "alacritty"}},
                             Env{{"TERM", "xterm-256color"}, {"VTE_VERSION", "7800"}},
                             Env{{"TERM", "xterm-256color"}, {"KONSOLE_VERSION", "240202"}}}) {
        auto env = other;
        env["XTERM_VERSION"] = "XTerm(390)";
        INFO(env["TERM"]);
        CHECK(wraps(env));
    }
}

TEST_CASE("ui links: a URL without the sentence around it", "[ui]") {
    const Links links{kAll, "."};
    const std::string pr = "https://github.com/acme/shop/pull/12";
    CHECK(clickable(links, "PRs: " + pr + " · merged") == Clickable{{pr, pr}});
    CHECK(clickable(links, "see (" + pr + "), or " + pr + ".") == Clickable{{pr, pr}, {pr, pr}});
    CHECK(clickable(links, "\x1b[4m" + pr + "\x1b[24m") == Clickable{{pr, pr}});
    const std::string wiki = "https://en.wikipedia.org/wiki/C_(language)";
    CHECK(clickable(links, wiki) == Clickable{{wiki, wiki}});
    CHECK(clickable(links, "http://x, on the local net") == Clickable{{"http://x", "http://x"}});
    CHECK(clickable(links, "https:// is no address").empty());
    CHECK(clickable(links, "http:// neither.").empty());
    // A cell can hold the first half of one: that is an address of something else.
    CHECK(clickable(links, "a │ https://github.com/acme/").empty());
    CHECK(clickable(links, "https://x.org/ü") ==
          Clickable{{"https://x.org/ü", "https://x.org/%C3%BC"}});
}

TEST_CASE("ui links: a PR number only once a forge said where it is", "[ui]") {
    Links links{kAll, "."};
    CHECK(clickable(links, "✓ PR #12 merged").empty());
    links.learn("#12", "https://github.com/acme/shop/pull/12");
    links.learn("#13", "javascript:alert(1)");
    CHECK(clickable(links, "PRs       #12 merged · #13 open · #120 · a#12") ==
          Clickable{{"#12", "https://github.com/acme/shop/pull/12"}});
    CHECK(clickable(links, "Waiting for CI on #12.") ==
          Clickable{{"#12", "https://github.com/acme/shop/pull/12"}});
}

TEST_CASE("ui links: `path:line` where the file is there", "[ui]") {
    const lol::test::TempDir dir;
    test::touch(dir.path(), ".git/HEAD");
    test::touch(dir.path(), "src/net/client.cpp");
    test::touch(dir.path(), "sub/x.txt");
    const auto file = "file://" + dir.path().string() + "/src/net/client.cpp";
    const Links links{kAll, dir.path() / "sub"}; // started below the repository's root
    CHECK(clickable(links, "starts at src/net/client.cpp:42.") ==
          Clickable{{"src/net/client.cpp:42", file + "#42"}});
    CHECK(clickable(links, "(\x1b[36m../src/net/client.cpp:42:7\x1b[39m)") ==
          Clickable{{"../src/net/client.cpp:42:7", file + "#42"}});
    CHECK(clickable(links, "x.txt:1 localhost:8080 gone.cpp:3 12:30 src/net:4 std::x v1.2:3") ==
          Clickable{{"x.txt:1", "file://" + dir.path().string() + "/sub/x.txt#1"}});
    // Not every opener takes a line.
    const Links plain{{.urls = true, .files = true}, dir.path()};
    CHECK(clickable(plain, "src/net/client.cpp:42") == Clickable{{"src/net/client.cpp:42", file}});
}

TEST_CASE("ui links: they change no row, and nothing a model wrote is one", "[ui]") {
    test::VtSink sink{8, 24};
    Screen screen{
        sink,
        {.size = {.rows = 8, .cols = 24}, .style = Style{}, .links = Links{{.urls = true}, "."}}};
    screen.learn_link("#12", "https://github.com/acme/shop/pull/12");
    REQUIRE(screen.open(1));
    const std::vector<std::string> lines{"PR #12 opened, and its text is a long one",
                                         "\x1b]8;;https://evil.example\x1b\\click\x1b]8;;\x1b\\"};
    REQUIRE(screen.print(lines));
    CHECK(sink.vt().row(0) == "PR #12 opened, and its t");
    CHECK(sink.vt().row(1) == "ext is a long one");
    CHECK(sink.vt().row(2) == "click");
    CHECK(sink.vt().wraps(0));
    CHECK(sink.vt().links() == Clickable{{"#12", "https://github.com/acme/shop/pull/12"}});
}
