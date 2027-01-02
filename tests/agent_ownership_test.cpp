// Ownership: real glob overlap, claims in worktrees, who wrote a path, and a roster that stays
// short however many paths are claimed.
#include "lol/agent/glob.hpp"
#include "lol/agent/ownership.hpp"

#include "support/agent_fakes.hpp"
#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <format>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace lol::agent;
using lol::agent::test::TempDir;

TEST_CASE("ownership: globs overlap only where some path matches both", "[agent][ownership]") {
    // Failure first: the old prefix test refused every claim against `**/…`.
    CHECK(globs_overlap("**/*.test.ts", "src/**/*.cpp") == false);
    CHECK(globs_overlap("**/*.test.ts", "src/**") == true);
    CHECK(globs_overlap("tests/**/*.test.ts", "src/**") == false);
    CHECK(globs_overlap("src/*.ts", "src/net/*.ts") == false); // `*` stays in one segment
    CHECK(globs_overlap("src/**/*.ts", "src/net/*.ts") == true);
    CHECK(globs_overlap("src/net", "src/net/a.cpp") == true); // a literal dir owns what is below
    CHECK(globs_overlap("src/net", "src/network/a.cpp") == false);
    CHECK(globs_overlap("src/{net,ui}/**", "src/ui/x.cpp") == true);
    CHECK(globs_overlap("src/{net,ui}/**", "src/db/x.cpp") == false);
    CHECK(globs_overlap("src/[ab].cpp", "src/c.cpp") == false);
    CHECK(globs_overlap("src/[ab].cpp", "src/?.cpp") == true);
    CHECK(globs_overlap("**/a/**", "x/**/b") == true); // x/a/b
    CHECK(globs_overlap("docs/**", "./docs/plans/**") == true);
    CHECK(globs_overlap("README.md", "docs/README.md") == false); // anchored at the root

    // More alternatives than are expanded: the caller decides on the files.
    std::string bomb;
    for (int i = 0; i < 5; ++i) {
        bomb += "{a,b,c,d}";
    }
    CHECK_FALSE(globs_overlap(bomb, "x").has_value());
}

TEST_CASE("ownership: sets that partly meet are both granted, the earliest claim owns the file",
          "[agent][ownership]") {
    TempDir dir;
    Ownership own{dir.path()};
    REQUIRE(own.claim("worker:src/ui", {"src/ui/**", "docs/idea/10-ui.md"}) == "");
    // Failure first: a real run lost two turns of main to refusals like these.
    CHECK(own.claim("worker:docs", {"docs/**"}) == "docs/idea/10-ui.md stays with worker:src/ui");
    CHECK(own.owner_of("docs/idea/10-ui.md") == "worker:src/ui");
    CHECK(own.owner_of("docs/idea/01-cli.md") == "worker:docs");
    CHECK_FALSE(own.authorize("worker:docs", "docs/idea/10-ui.md"));
    CHECK(own.authorize("worker:src/ui", "docs/idea/10-ui.md"));

    REQUIRE(own.claim("worker:screen", {"src/app/*screen*"}) == "");
    CHECK(own.claim("worker:repl", {"src/app/repl*"}) ==
          "src/app/*screen* stays with worker:screen");
    CHECK(own.owner_of("src/app/repl_screen.cpp") == "worker:screen"); // both match: the first
    CHECK(own.owner_of("src/app/repl_desk.cpp") == "worker:repl");

    // A directory is no file: it is granted less what is held in it.
    CHECK(own.claim("worker:src", {"src"}) ==
          "src/app/repl* stays with worker:repl; src/app/*screen* stays with worker:screen; "
          "src/ui/** stays with worker:src/ui");
    CHECK(own.owner_of("src/main.cpp") == "worker:src");
}

TEST_CASE("ownership: a claim is refused when it would not get what it names",
          "[agent][ownership]") {
    TempDir dir;
    Ownership own{dir.path()};
    REQUIRE(own.claim("worker:net", {"src/net/**"}));
    REQUIRE(own.claim("worker:md", {"**/*.md"}));
    REQUIRE(own.claim("worker:lib", {"lib", "tests/a.cpp"}));
    REQUIRE(own.claim("worker:two", {"{one,two}/**/*"}));

    struct Row {
        std::vector<std::string> globs;
        std::string_view met; // empty: granted
    };

    for (const auto& [globs, met] : std::vector<Row>{
             {{"src/net/a.cpp"}, "src/net/** held by worker:net"}, // a file another holds
             {{"docs/a.md"}, "**/*.md held by worker:md"},
             {{"tests/a.cpp"}, "tests/a.cpp held by worker:lib"},
             {{"free/**", "docs/a.md"}, "**/*.md held by worker:md"}, // one of several
             {{"src/net/**"}, "src/net/** held by worker:net"},       // the same
             {{"**/*.md"}, "**/*.md held by worker:md"},
             {{"src/net"}, "src/net/** held by worker:net"}, // the same, spelled another way
             {{"src/net/**/*"}, "src/net/** held by worker:net"},
             {{"src/net/tls/*.cpp"}, "src/net/** held by worker:net"}, // wholly inside
             {{"lib/**"}, "lib held by worker:lib"},
             {{"lib/{x,y}/*.h"}, "lib held by worker:lib"},
             {{"two/x/**"}, "{one,two}/**/* held by worker:two"},
             {{"{one,lib}/**"}, "lib held by worker:lib"}, // each half inside another's
             {{"{one,three}/**"}, ""},                     // half of it is free
             {{"src/net*"}, ""},                           // src/network.cpp
             {{"tests/*.cpp"}, ""},
             {{"docs"}, ""}}) {
        INFO(globs.back());
        const auto claimed = own.claim("worker:new", globs);
        CHECK(claimed.has_value() == met.empty());
        if (!claimed) {
            CHECK(claimed.error() ==
                  std::format("files_owned {} overlaps {}; two agents never write one file",
                              globs.back(),
                              met));
        }
        own.release("worker:new");
    }
}

TEST_CASE("ownership: what a released claim held goes to the next live one, in the order of time",
          "[agent][ownership]") {
    TempDir dir;
    Ownership own{dir.path()};
    REQUIRE(own.claim("worker:z", {"src/a.cpp"}));
    REQUIRE(own.claim("worker:m", {"src/*.cpp"}));
    REQUIRE(own.claim("worker:a", {"src/**"}));
    CHECK(own.owner_of("src/a.cpp") == "worker:z");
    // The same set claimed again keeps its place, and a refused one changes nothing.
    CHECK(own.claim("worker:m", {"src/*.cpp"}) == "src/a.cpp stays with worker:z");
    CHECK_FALSE(own.claim("worker:z", {"src/b.cpp"}));
    CHECK(own.owner_of("src/b.cpp") == "worker:m");
    own.release("worker:z");
    CHECK(own.owner_of("src/a.cpp") == "worker:m");
    CHECK(own.check_write("worker:m", "src/a.cpp"));
    CHECK_FALSE(own.claim("worker:z", {"src/a.cpp"})); // held by now
    own.release("worker:m");
    CHECK(own.owner_of("src/a.cpp") == "worker:a");
    own.release("worker:a");
    CHECK(own.check_write("main", "src/a.cpp"));
}

TEST_CASE("ownership: a directory in brackets is claimed by its name", "[agent][ownership]") {
    // Failure first: `app/[slug]/**` was the class of s, l, u and g. Its worker was refused the
    // files of its own set, and had `app/s/` instead.
    TempDir dir;
    dir.write("app/[slug]/page.tsx", "x");
    dir.write("app/{id}/page.tsx", "x");
    Ownership own{dir.path()};
    const auto may = [&own](std::string_view who, const char* path) {
        return own.check_write(who, path).has_value();
    };
    CHECK(own.claim("worker:slug", {"app/[slug]/**", "app/{id}/**"}) == "");
    CHECK(may("worker:slug", "app/[slug]/page.tsx"));
    CHECK(may("worker:slug", "app/{id}/new/page.tsx"));
    CHECK_FALSE(may("worker:slug", "app/s/page.tsx"));
    CHECK_FALSE(may("main", "app/[slug]/page.tsx"));
    CHECK(own.owner_of("app/[slug]/layout.tsx") == "worker:slug");
    CHECK(own.roster("main") == "worker:slug: app/[slug]/**, app/{id}/**");

    // Not there yet: a new route is claimed by the name it will have.
    CHECK(own.claim("worker:new", {"app/blog/[...rest]/page.tsx", "lib/[a]/**"}) == "");
    CHECK(may("worker:new", "app/blog/[...rest]/page.tsx"));
    CHECK_FALSE(may("worker:new", "app/blog/r/page.tsx"));
    CHECK(may("worker:new", "lib/[a]/x/y.ts"));
    CHECK_FALSE(may("worker:new", "lib/a/x.ts"));

    // Beside a wildcard it is a class, as ever; and a claim on all has every name.
    CHECK(own.claim("worker:docs", {"docs/[0-9]*.md"}) == "");
    CHECK(may("worker:docs", "docs/01-a.md"));
    CHECK_FALSE(may("worker:docs", "docs/[0-9]x.md"));
    CHECK(own.claim("worker:app", {"app/**"}) ==
          "app/blog/[...rest]/page.tsx stays with worker:new; app/[slug]/**, app/{id}/** stay with "
          "worker:slug");
    CHECK(may("worker:app", "app/[other]/page.tsx"));
    const auto again = own.claim("worker:late", {"app/[slug]/page.tsx"});
    REQUIRE_FALSE(again);
    CHECK(again.error() == "files_owned app/[slug]/page.tsx overlaps app/[slug]/** held by "
                           "worker:slug; two agents never write one file");
    CHECK(own.covers({"app/[slug]/**"}, "app/[slug]/x.tsx"));
    CHECK_FALSE(own.covers({"app/[slug]/**"}, "app/s/x.tsx"));
}

TEST_CASE("ownership: a claim in the checkout never reaches into a worktree",
          "[agent][ownership]") {
    TempDir dir;
    Ownership own{dir.path()};
    // Failure first: `**/*.md` in the checkout took README.md from every worktree's worker.
    REQUIRE(own.claim("worker:all", {"**"}));
    CHECK(own.claim("worker:auth", {".claude/worktrees/auth"}) == "");
    CHECK(own.owner_of(".claude/worktrees/auth/README.md") == "worker:auth");
    CHECK(own.owner_of(".claude/agents/a.md") == "worker:all");
    CHECK_FALSE(own.owner_of(".claude/worktrees/billing/README.md"));
}

TEST_CASE("ownership: a glob past the alternatives it expands is refused, never walked",
          "[agent][ownership]") {
    TempDir dir;
    Ownership own{dir.path()};
    std::string bomb;
    for (int i = 0; i < 5; ++i) {
        bomb += "{a,b,c,d}/";
    }
    bomb += "*.cpp";
    const auto refused = own.claim("worker:bomb", {bomb});
    REQUIRE_FALSE(refused);
    CHECK(refused.error() == std::format("files_owned {} has more than 256 {{a,b}} alternatives: "
                                         "split the braces into several globs",
                                         bomb));
    CHECK(own.roster("main") == "none");
    CHECK(own.claim("worker:split", {"{a,b,c,d}/{a,b,c,d}/*.cpp"})); // 16: decided exactly
}

TEST_CASE("ownership: a worktree's claim never meets the checkout's or another worktree's",
          "[agent][ownership]") {
    TempDir dir;
    Ownership own{dir.path()};
    REQUIRE(own.claim("worker:auth", {".claude/worktrees/auth"}));
    REQUIRE(own.claim("worker:billing", {".claude/worktrees/billing/src/**"}));
    REQUIRE(own.claim("worker:src", {"src/**"}));
    CHECK(own.owner_of(".claude/worktrees/auth/src/a.cpp") == "worker:auth");
    CHECK(own.owner_of(".claude/worktrees/billing/src/a.cpp") == "worker:billing");
    CHECK(own.owner_of("src/a.cpp") == "worker:src");
    // Two workers in one worktree still never share a file.
    CHECK_FALSE(own.claim("worker:auth2", {".claude/worktrees/auth/src/**"}));
    // The refusal says whom to mail, and how.
    const auto refused = own.check_write("worker:src", ".claude/worktrees/auth/README.md");
    REQUIRE_FALSE(refused);
    CHECK(refused.error() ==
          ".claude/worktrees/auth/README.md is owned by worker:auth, report the collision "
          "instead: send {\"to\": \"worker:auth\", \"text\": \"need "
          ".claude/worktrees/auth/README.md changed: <the change>\"}");
    CHECK_FALSE(own.check_write("main", ".claude/worktrees/auth/README.md"));
}

TEST_CASE("ownership: an allowed write is remembered, a refused one is not", "[agent][ownership]") {
    TempDir dir;
    Ownership own{dir.path()};
    REQUIRE(own.claim("worker:src", {"src/**"}));
    CHECK(own.authorize("worker:src", dir.path() / "src/a.cpp"));
    CHECK_FALSE(own.authorize("worker:src", dir.path() / "lib/b.cpp"));
    CHECK(own.authorize("main", "lib/b.cpp"));
    CHECK(lol::test::must(own.last_write("src/a.cpp")).agent == "worker:src");
    CHECK(lol::test::must(own.last_write(dir.path() / "lib/b.cpp")).agent == "main");
    CHECK_FALSE(own.last_write("src/c.cpp"));
}

TEST_CASE("ownership: a roster of thousands of paths is one short line", "[agent][ownership]") {
    // Proves: an agent's thousands of paths, and hundreds of agents, both stay under the roster's
    // size. Two boards: each claim is compared with every path another agent holds.
    TempDir dir;
    Ownership own{dir.path()};
    std::vector<std::string> many;
    for (int i = 0; i < 3000; ++i) {
        many.push_back(std::format("src/net/f{}.cpp", i));
    }
    many.emplace_back("docs/net.md");
    REQUIRE(own.claim("worker:net", many));
    REQUIRE(own.claim("worker:ui", {"src/ui/**"}));
    const auto line = own.roster("main");
    CHECK(line == "worker:net: docs/net.md, src/net/ (3000 paths); worker:ui: src/ui/**");

    Ownership crowd{dir.path()};
    for (int i = 0; i < 400; ++i) {
        REQUIRE(
            crowd.claim(std::format("worker:{}", i), {std::format("pkg{}/very/long/dir/**", i)}));
    }
    const auto capped = crowd.roster("main");
    CHECK(capped.size() < kRosterBytes + 64);
    CHECK(capped.ends_with("more agents"));
}

TEST_CASE("ownership: whatever is claimed, the index answers as each glob on its own would",
          "[agent][ownership]") {
    TempDir dir;
    std::mt19937_64 dice{7};
    const auto pick = [&dice](std::size_t n) { return dice() % n; };
    constexpr std::array<std::string_view, 7> kNames{"a", "b", "a-b", "a.c", "*", "?", "{a,b}"};
    // `a/b`, `a-b/*/a`, `**/a.c`, `a/**`; without `wild` a path.
    const auto any = [&](bool wild) {
        std::string out = wild && pick(6) == 0 ? "**/" : "";
        for (auto n = 1 + pick(3); n > 0; --n) {
            out += std::string(kNames.at(pick(wild ? kNames.size() : 4))) + (n > 1 ? "/" : "");
        }
        return out + (wild && pick(6) == 0 ? "/**" : "");
    };

    struct Claim {
        std::string agent;
        std::vector<std::string> globs;
    };

    for (int board = 0; board < 60; ++board) {
        Ownership own{dir.path()};
        std::vector<Claim> held; // in the order of time
        // The first claim that matches, but for `except`'s.
        const auto owner = [&held](std::string_view path, std::string_view except = {}) {
            const auto it = std::ranges::find_if(held, [&](const Claim& c) {
                return c.agent != except && std::ranges::any_of(c.globs, [&](const std::string& g) {
                           return glob_match_anchored(g, path);
                       });
            });
            return it == held.end() ? std::optional<std::string>{} : std::optional{it->agent};
        };
        for (int turn = 0; turn < 12; ++turn) {
            const auto agent = std::format("w{}", pick(5));
            const auto is_agent = [&agent](const Claim& c) { return c.agent == agent; };
            if (pick(5) == 0) {
                own.release(agent);
                std::erase_if(held, is_agent);
            }
            std::vector<std::string> globs;
            for (auto n = 1 + pick(3); n > 0; --n) {
                globs.push_back(any(pick(2) == 0));
            }
            // Another has the path, or all of the directory of that name.
            const auto taken = [&](const std::string& path) {
                return owner(path, agent) ||
                       (owner(path + "/new", agent) && owner(path + "/new/new", agent));
            };
            const auto wild = [](std::string_view g) { return g.find_first_of("*?{") < g.size(); };
            const auto claimed = own.claim(agent, globs);
            INFO(agent << " claims " << globs.front() << " and " << globs.size() - 1
                       << " more: " << (claimed ? "granted, " + *claimed : claimed.error()));
            if (!claimed) {
                // Refused for one that would get nothing, or not the path it names.
                const auto nothing_left = [&](const std::string& g) {
                    if (!wild(g)) {
                        return taken(g);
                    }
                    for (int i = 0; i < 40; ++i) {
                        const auto path = any(false);
                        if (glob_match_anchored(g, path) && !owner(path, agent)) {
                            return false;
                        }
                    }
                    return true;
                };
                // `b/{a,c}` names two paths.
                REQUIRE(std::ranges::any_of(globs, [&](const std::string& g) {
                    return std::ranges::all_of(glob_alternatives(g).value(), nothing_left);
                }));
            } else {
                // The same set again keeps its place; another is a new claim.
                const auto last = std::ranges::find_if(held, is_agent);
                if (last == held.end() || last->globs != globs) {
                    REQUIRE(std::ranges::none_of(globs, [&](const std::string& g) {
                        return !wild(g) && owner(g, agent).has_value();
                    }));
                    std::erase_if(held, is_agent);
                    held.push_back({agent, globs});
                }
            }
            for (int i = 0; i < 4; ++i) {
                const auto path = any(false);
                INFO(path);
                const auto now = owner(path);
                REQUIRE(own.owner_of(path) == now);
                // What it named and another keeps is said.
                if (claimed && now && *now != agent &&
                    std::ranges::any_of(globs, [&](const std::string& g) {
                        return glob_match_anchored(g, path);
                    })) {
                    REQUIRE(claimed->contains("with " + *now));
                }
            }
        }
    }
}

TEST_CASE("ownership: claims, writes and releases from many threads keep one owner per path",
          "[agent][ownership][concurrency]") {
    TempDir dir;
    Ownership own{dir.path()};
    constexpr int kThreads = 8;
    constexpr int kRounds = 200;
    std::atomic<int> won{0};
    std::atomic<int> refused{0}; // writes inside its own live claim: never refused
    {
        std::vector<std::jthread> threads;
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([&own, &won, &refused, t] {
                const auto me = std::format("worker:{}", t);
                for (int i = 0; i < kRounds; ++i) {
                    // Everyone wants `shared/**` now and then: at most one holds it at a time.
                    if (i % 10 == 0 && own.claim(me, {"shared/**"})) {
                        ++won;
                        refused += own.authorize(me, std::format("shared/{}.txt", t)) ? 0 : 1;
                        own.release(me);
                    }
                    if (own.claim(me, {std::format("own{}/**", t)})) {
                        refused += own.authorize(me, std::format("own{}/{}.cpp", t, i)) ? 0 : 1;
                        (void)own.owner_of(std::format("own{}/x.cpp", t));
                        (void)own.roster(me);
                        own.release(me);
                    }
                }
            });
        }
    }
    CHECK(won.load() >= 1);
    CHECK(refused.load() == 0);
    CHECK(own.roster("main") == "none");
    for (int t = 0; t < kThreads; ++t) {
        CHECK(lol::test::must(own.last_write(std::format("own{}/{}.cpp", t, kRounds - 1))).agent ==
              std::format("worker:{}", t));
    }
    CHECK(own.writes() >= static_cast<std::uint64_t>(kThreads * kRounds));
}

TEST_CASE("ownership: `.` owns the whole tree; an empty entry is refused", "[agent][ownership]") {
    TempDir dir;
    for (const auto* whole : {".", "./", "**"}) {
        INFO(whole);
        Ownership own(dir.path());
        // Failure first: `.` was kept literal and owned nothing, so every write was refused.
        REQUIRE(own.claim("worker:all", {whole}));
        CHECK(own.check_write("worker:all", dir.path() / "src/net/a.cpp"));
        CHECK(own.owner_of("README.md") == "worker:all");
        CHECK_FALSE(own.claim("worker:b", {"src/**"}));
    }
    Ownership own(dir.path());
    const auto empty = own.claim("worker:x", {""});
    REQUIRE_FALSE(empty);
    CHECK(empty.error().contains("empty entry"));
}
