#include "lol/os/fd.hpp"
#include "lol/tools/walk.hpp"
#include "lol/tools/workers.hpp"

#include "support/tools_fakes.hpp"
#include <fcntl.h>
#include <sys/stat.h>

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/thread_pool.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <format>
#include <fstream>
#include <future>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using lol::test::put;
using lol::test::TempDir;
using namespace lol::tools::search;

namespace {

std::vector<std::string> walked(const std::filesystem::path& root,
                                std::vector<std::filesystem::path> skip = {},
                                bool root_may_be_ignored = false) {
    std::vector<std::string> out;
    (void)walk(WalkOptions{.root = root,
                           .skip = std::move(skip),

                           .root_may_be_ignored = root_may_be_ignored},
               [&](const WalkEntry& e) {
                   out.emplace_back(e.rel);
                   return true;
               });
    return out;
}

} // namespace

TEST_CASE("wildmatch refuses what git refuses", "[tools][walk]") {
    struct Row {
        const char* pattern;
        const char* path;
        bool match;
    };

    const std::vector<Row> rows{
        {.pattern = "*.log", .path = "a/b.log", .match = false}, // `*` never crosses '/'
        {.pattern = "a?c", .path = "a/c", .match = false},
        {.pattern = "[!a]x", .path = "ax", .match = false},
        {.pattern = "[z-a]", .path = "m", .match = false},
        {.pattern = "a/**/b", .path = "a/xb", .match = false},
        {.pattern = "[abc", .path = "b", .match = false}, // unterminated class is a literal '['
        {.pattern = "*.log", .path = "b.log", .match = true},
        {.pattern = "a/**/b", .path = "a/b", .match = true},
        {.pattern = "[z-a]", .path = "z", .match = true},    // the range is empty, its start is not
        {.pattern = "a[/]b", .path = "a/b", .match = false}, // no class holds a '/'
        {.pattern = "a[/]b", .path = "a[/]b", .match = false},
        {.pattern = "a[/x]b", .path = "axb", .match = true},
        {.pattern = "a\\/b", .path = "a/b", .match = true},
        {.pattern = "a/**", .path = "a", .match = false}, // below it, not the directory
        {.pattern = "**/a/*/**/c", .path = "a/a/b/a/x/y/c", .match = true},
        {.pattern = "**/a/*/**/c", .path = "a/b/a/c", .match = true},
        {.pattern = "**/a/*/**/c", .path = "b/a/c", .match = false},
        {.pattern = "**/b/**/c.ts", .path = "b/x/b/d.ts", .match = false},
        {.pattern = "a/**/b", .path = "a/x/y/b", .match = true},
        {.pattern = "**/foo", .path = "foo", .match = true},
        {.pattern = "**/foo", .path = "x/y/foo", .match = true},
        {.pattern = "a/**", .path = "a/x/y", .match = true},
        {.pattern = "[a-c]x", .path = "bx", .match = true},
        {.pattern = "[!a]x", .path = "bx", .match = true},
        {.pattern = "\\*x", .path = "*x", .match = true},
        {.pattern = "[abc", .path = "[abc", .match = true},
        {.pattern = "src/*.ts", .path = "src/a.ts", .match = true},
        {.pattern = "x**y", .path = "xaby", .match = true}, // `**` not a whole segment acts as `*`
    };
    for (const auto& r : rows) {
        INFO(r.pattern << " vs " << r.path);
        CHECK(wildmatch(r.pattern, r.path) == r.match);
    }
}

TEST_CASE("wildmatch with many stars and a missing suffix stays polynomial", "[tools][walk]") {
    const std::string path(200, 'a');
    CHECK_FALSE(wildmatch("*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*b", path));
    CHECK_FALSE(wildmatch("**/*a*a*a*a*a*a*a*a*a*a*a*a*b", "x/y/" + path));
    CHECK(wildmatch("*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a", path));
    std::string deep;
    std::string pattern;
    for (int i = 0; i < 400; ++i) {
        deep += "a/";
        pattern += i % 8 == 0 ? "**/a/" : "";
    }
    CHECK_FALSE(wildmatch(pattern + "b", deep + "c"));
    CHECK(wildmatch(pattern + "c", deep + "c"));
}

TEST_CASE("expand_braces refuses past its budget instead of materialising it", "[tools][walk]") {
    std::string over;
    for (int i = 0; i < 25; ++i) {
        over += "{a,b}";
    }
    const auto refused = expand_braces(over);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().find("more than 1024 brace alternatives") != std::string::npos);
    CHECK(expand_braces("{a,b}{a,b}{a,b}{a,b}{a,b}{a,b}{a,b}{a,b}{a,b}{a,b}")
              .value_or(std::vector<std::string>{})
              .size() == 1024);
}

TEST_CASE("expand_braces refuses thousands of groups by counting, before copying the pattern",
          "[tools][walk]") {
    std::string groups;
    for (int i = 0; i < 5000; ++i) {
        groups += "{a,b}";
    }
    const auto refused = expand_braces(groups);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().find("more than 1024 brace alternatives") != std::string::npos);
    std::string nested; // deep nesting counts as over budget instead of recursing without end
    for (int i = 0; i < 2000; ++i) {
        nested += "{a,";
    }
    nested += "b";
    for (int i = 0; i < 2000; ++i) {
        nested += "}";
    }
    CHECK_FALSE(expand_braces(nested).has_value());
    CHECK(expand_braces("{x,y}/{1,2,3}").value_or(std::vector<std::string>{}).size() == 6);
}

TEST_CASE("expand_braces and split_glob", "[tools][walk]") {
    CHECK(expand_braces("x{y}").value_or(std::vector<std::string>{}) ==
          std::vector<std::string>{"x{y}"});
    CHECK(expand_braces("*.{ts,tsx}").value_or(std::vector<std::string>{}) ==
          std::vector<std::string>{"*.ts", "*.tsx"});
    CHECK(expand_braces("{a,b}/{c,d}").value_or(std::vector<std::string>{}) ==
          std::vector<std::string>{"a/c", "a/d", "b/c", "b/d"});
    CHECK(expand_braces("{a,{b,c}}").value_or(std::vector<std::string>{}) ==
          std::vector<std::string>{"a", "b", "c"});

    // In a file glob one alternative is enough, as rg has it: `**/*.{c}` found nothing.
    const auto globs = [](std::string_view glob) {
        return expand_glob(glob).value_or(std::vector<std::string>{});
    };
    CHECK(globs("**/*.{c}") == std::vector<std::string>{"**/*.c"});
    CHECK(globs("{x{y}}{1,2}") == std::vector<std::string>{"xy1", "xy2"});
    CHECK(globs(R"(app/\{id\}/*.{c})") == std::vector<std::string>{R"(app/\{id\}/*.c)"});

    CHECK(split_glob("*.ts").prefix.empty());
    CHECK(split_glob("src/api/**/*.ts").prefix == "src/api");
    CHECK(split_glob("src/api/**/*.ts").rest == "**/*.ts");
    CHECK(split_glob("src/a.ts").prefix == "src");
    CHECK(split_glob("src/a.ts").rest == "a.ts");
    CHECK(split_glob("/abs/dir/*.c").prefix == "/abs/dir");
}

TEST_CASE("IgnoreRules: git's matching table", "[tools][walk]") {
    const auto rules = IgnoreRules::parse("# comment\n"
                                          "\n"
                                          "*.log\n"
                                          "!keep.log\n"
                                          "build/\n"
                                          "/root-only.txt\n"
                                          "docs/*.md\n"
                                          "**/gen/**\n"
                                          "\\#hash\n"
                                          "trailing   \n");

    struct Row {
        const char* rel;
        bool is_dir;
        std::optional<bool> want;
    };

    const std::vector<Row> rows{
        {.rel = "src/main.cpp", .is_dir = false, .want = std::nullopt}, // no rule
        {.rel = "build",
         .is_dir = false,
         .want = std::nullopt}, // dir-only rule, a file named build
        {.rel = "sub/root-only.txt", .is_dir = false, .want = std::nullopt}, // anchored to this dir
        {.rel = "docs/sub/a.md", .is_dir = false, .want = std::nullopt},     // `*` stops at '/'
        {.rel = "a.log", .is_dir = false, .want = true},
        {.rel = "deep/x/a.log", .is_dir = false, .want = true}, // unanchored: any depth
        {.rel = "keep.log", .is_dir = false, .want = false},    // negation re-includes
        {.rel = "build", .is_dir = true, .want = true},
        {.rel = "x/build", .is_dir = true, .want = true},
        {.rel = "root-only.txt", .is_dir = false, .want = true},
        {.rel = "docs/a.md", .is_dir = false, .want = true},
        {.rel = "a/gen/b/c.txt", .is_dir = false, .want = true},
        {.rel = "#hash", .is_dir = false, .want = true},
        {.rel = "trailing", .is_dir = false, .want = true},
    };
    for (const auto& r : rows) {
        INFO(r.rel);
        CHECK(rules.match(r.rel, r.is_dir) == r.want);
    }
}

TEST_CASE("IgnoreRules: a BOM at the start of the file is no part of the first rule",
          "[tools][walk]") {
    // FT30: `\xEF\xBB\xBFbuild/` matched nothing, so build/ was searched.
    const auto rules = IgnoreRules::parse("\xEF\xBB\xBF"
                                          "build/\n");
    CHECK(rules.match("build", true) == std::optional<bool>(true));
}

TEST_CASE("walk never enters .git, pruned dirs, ignored dirs or symlinks", "[tools][walk]") {
    const TempDir t;
    (void)put(t, ".git/config", "x");
    (void)put(t, "node_modules/pkg/index.js", "x");
    (void)put(t, "src/ok.cpp", "x");
    (void)put(t, "ignored_dir/x.cpp", "x");
    (void)put(t, ".gitignore", "ignored_dir/\n*.tmp\n");
    (void)put(t, "src/a.tmp", "x");
    (void)put(t, "tmp/lol/bash/1.log", "x");
    std::filesystem::create_directory_symlink(t.path(), t / "src/loop");
    std::filesystem::create_symlink(t / "src/ok.cpp", t / "src/link.cpp");

    const auto files = walked(t.path(), {t / "tmp/lol"});
    CHECK(files == std::vector<std::string>{".gitignore", "src/ok.cpp"});
}

TEST_CASE("walk: deeper .gitignore beats shallower, info/exclude is the weakest", "[tools][walk]") {
    const TempDir t;
    (void)put(t, ".git/info/exclude", "*.secret\nexcluded.txt\n");
    (void)put(t, ".gitignore", "*.gen\n!excluded.txt\n");
    (void)put(t, "a/.gitignore", "!keep.gen\n");
    (void)put(t, "a/keep.gen", "x");
    (void)put(t, "a/drop.gen", "x");
    (void)put(t, "b/drop.gen", "x");
    (void)put(t, "k.secret", "x");
    (void)put(t, "excluded.txt", "x");

    const auto files = walked(t.path());
    CHECK(files ==
          std::vector<std::string>{".gitignore", "a/.gitignore", "a/keep.gen", "excluded.txt"});
}

TEST_CASE("walk of a subdirectory still honours the repo root's rules", "[tools][walk]") {
    const TempDir t;
    std::filesystem::create_directories(t / ".git");
    (void)put(t, ".gitignore", "*.log\nsrc/gen/\n");
    (void)put(t, "src/a.cpp", "x");
    (void)put(t, "src/a.log", "x");
    (void)put(t, "src/gen/b.cpp", "x");

    CHECK(walked(t / "src") == std::vector<std::string>{"a.cpp"});
}

TEST_CASE("walk: a FIFO named .gitignore does not hang the walk", "[tools][walk]") {
    const TempDir t;
    (void)put(t, "a.txt", "x");
    REQUIRE(::mkfifo((t / ".gitignore").c_str(), 0600) == 0);
    CHECK(walked(t.path()) == std::vector<std::string>{"a.txt"});
}

TEST_CASE("walk: a glob root under an ignored directory is skipped only when asked",
          "[tools][walk]") {
    const TempDir t;
    std::filesystem::create_directories(t / ".git");
    (void)put(t, ".gitignore", "gen/\na/b/\nk/*\n!k/keep/\n");
    (void)put(t, "gen/out.ts", "x");
    (void)put(t, "a/b/c/d.ts", "x");
    (void)put(t, "k/keep/e.ts", "x");
    CHECK(walked(t / "gen", {}, true).empty());
    CHECK(walked(t / "a/b/c", {}, true).empty());
    CHECK(walked(t / "k/keep", {}, true) == std::vector<std::string>{"e.ts"});
    CHECK(walked(t / "gen") == std::vector<std::string>{"out.ts"}); // a named root is walked
}

TEST_CASE("walk stops when the callback says so", "[tools][walk]") {
    const TempDir t;
    (void)put(t, "a.txt", "x");
    (void)put(t, "b.txt", "x");
    int seen = 0;
    (void)walk(WalkOptions{.root = t.path(), .skip = {}}, [&](const WalkEntry&) {
        ++seen;
        return false;
    });
    CHECK(seen == 1);
}

TEST_CASE("display_path is cwd-relative inside the cwd, absolute outside", "[tools][walk]") {
    CHECK(display_path("/r/src/a.cpp", "/r") == "src/a.cpp");
    CHECK(display_path("/other/a.cpp", "/r") == "/other/a.cpp");
    CHECK(display_path("/a.cpp", "/r") == "/a.cpp");
    CHECK(display_path("/r/..a.cpp", "/r") == "..a.cpp"); // a name, not the parent
    CHECK(display_path("/r", "/r") == ".");
}

TEST_CASE("wildmatch: POSIX named classes inside a bracket expression", "[tools][walk]") {
    CHECK(wildmatch("[[:digit:]]-local.txt", "1-local.txt"));
    CHECK_FALSE(wildmatch("[[:digit:]]-local.txt", "a-local.txt"));
    CHECK(wildmatch("[[:alpha:]_]x", "_x"));
    CHECK(wildmatch("[![:space:]]", "a"));
    CHECK_FALSE(wildmatch("[![:space:]]", " "));
}

TEST_CASE("walk: many workers give the files in the order one gives them",
          "[tools][walk][concurrency]") {
    boost::asio::thread_pool pool(4);
    const TempDir t;
    (void)put(t, ".gitignore", "*.log\nskip_*/\n");
    for (int a = 0; a < 12; ++a) {
        for (int b = 0; b < 6; ++b) {
            for (int c = 0; c < 5; ++c) {
                (void)put(t, std::format("d{}/e{}/f{}.txt", a, b, c), "x");
                (void)put(t, std::format("d{}/e{}/g{}.log", a, b, c), "x");
            }
            (void)put(t, std::format("d{}/skip_{}/h.txt", a, b), "x");
        }
        (void)put(t, std::format("top{}.txt", a), "x");
    }
    auto listed = [&](std::size_t threads) {
        std::vector<std::string> out;
        // The pool: without it every walk is the caller's alone, and nothing runs in parallel.
        const auto stats =
            walk(WalkOptions{.root = t.path(), .pool = pool.get_executor(), .threads = threads},
                 [&](const WalkEntry& e) {
                     out.emplace_back(e.rel);
                     return true;
                 });
        CHECK(stats.files == out.size());
        return out;
    };
    const auto one = listed(1);
    CHECK(one.size() == (12 * 6 * 5) + 12 + 1);
    CHECK(one.front() == ".gitignore");
    CHECK(one.back() == "top9.txt");
    CHECK(listed(8) == one);
    CHECK(listed(3) == one);
}

TEST_CASE("walk: an early stop with many workers ends the walk", "[tools][walk][concurrency]") {
    boost::asio::thread_pool pool(4);
    const TempDir t;
    for (int a = 0; a < 50; ++a) {
        (void)put(t, std::format("d{:02}/f.txt", a), "x");
    }
    std::vector<std::string> seen;
    (void)walk(WalkOptions{.root = t.path(), .pool = pool.get_executor()}, [&](const WalkEntry& e) {
        seen.emplace_back(e.rel);
        return seen.size() < 3;
    });
    CHECK(seen == std::vector<std::string>{"d00/f.txt", "d01/f.txt", "d02/f.txt"});
}

TEST_CASE("walk: a stop from the caller ends the walk; a pool with no thread to spare still "
          "finishes it",
          "[tools][walk][concurrency]") {
    const TempDir t;
    for (int a = 0; a < 30; ++a) {
        (void)put(t, std::format("d{:02}/f.txt", a), "x");
    }
    std::stop_source stop;
    std::size_t seen = 0;
    boost::asio::thread_pool pool(2);
    (void)walk(WalkOptions{.root = t.path(), .pool = pool.get_executor(), .stop = stop.get_token()},
               [&](const WalkEntry&) {
                   if (++seen == 5) {
                       stop.request_stop();
                   }
                   return true;
               });
    CHECK(seen == 5);
    // every pool thread busy (blocked until the walk is over): the caller lists it all alone
    boost::asio::thread_pool busy(1);
    std::promise<void> release;
    auto gate = release.get_future().share();
    boost::asio::post(busy, [gate] { gate.wait(); });
    std::size_t all = 0;
    (void)walk(WalkOptions{.root = t.path(), .pool = busy.get_executor()}, [&](const WalkEntry&) {
        ++all;
        return true;
    });
    release.set_value();
    CHECK(all == 30);
}

TEST_CASE("walk: build output is pruned unless git tracks it, and the prune is said",
          "[tools][walk]") {
    const TempDir t;
    std::filesystem::create_directories(t / ".git");
    (void)put(t, ".gitignore", "ignored/\n");
    (void)put(t, "build/tracked.cpp", "x");
    (void)put(t, "sub/dist/out.js", "x");
    (void)put(t, "ignored/build/x.cpp", "x");
    (void)put(t, "vendor/lib.c", "x");
    (void)put(t, "web/app.min.js", "x");
    (void)put(t, "web/lib.min.js", "x");
    (void)put(t, "node_modules/p/i.js", "x");
    auto run = [&](std::shared_ptr<const Tracked> tracked) {
        std::vector<std::string> out;
        auto stats = walk(WalkOptions{.root = t.path(), .tracked = std::move(tracked)},
                          [&](const WalkEntry& e) {
                              out.emplace_back(e.rel);
                              return true;
                          });
        return std::pair{out, stats.pruned};
    };
    // no git information (outside a repo): every prunable is pruned
    const auto [none, none_pruned] = run(nullptr);
    CHECK(none == std::vector<std::string>{".gitignore"});
    CHECK(none_pruned.names == std::vector<std::string>{"build", "sub/dist", "vendor"});
    // git tracks build/ and one bundle: those are walked; the rest stays out and is named
    const auto [some, some_pruned] = run(
        std::make_shared<const Tracked>(Tracked{.dirs = {"build"}, .files = {"web/lib.min.js"}}));
    CHECK(some == std::vector<std::string>{".gitignore", "build/tracked.cpp", "web/lib.min.js"});
    CHECK(some_pruned.names == std::vector<std::string>{"sub/dist", "vendor"});
    CHECK(pruned_note(some_pruned).starts_with("2 dirs pruned: sub/dist, vendor"));
    CHECK(pruned_note({}).empty());
}

TEST_CASE("walk: a prefix gate enters only the way to its prefixes, names them", "[tools][walk]") {
    const PrefixGate gate({"src/api", "build"});
    CHECK(gate("src") == Enter::named);
    CHECK(gate("src/api") == Enter::named);
    CHECK(gate("src/api/v1") == Enter::yes);
    CHECK(gate("src/apix") == Enter::no);
    CHECK(gate("docs") == Enter::no);
    CHECK(gate("build") == Enter::named);
    CHECK_FALSE(gate.everything());
    CHECK(PrefixGate({"", "x"}).everything());
    CHECK(PrefixGate({""})("anything/at/all") == Enter::yes);
}

TEST_CASE("IgnoreRules: the precompiled shapes match as wildmatch does", "[tools][walk]") {
    const auto rules = IgnoreRules::parse("*.o\nbuild\ncache*\n/root.txt\ndocs/*.md\n!keep.o\n");

    struct Row {
        const char* rel;
        bool is_dir;
        std::optional<bool> want;
    };

    for (const auto& r : std::vector<Row>{
             {.rel = "a/b/x.o", .is_dir = false, .want = true},
             {.rel = "keep.o", .is_dir = false, .want = false},
             {.rel = "src/build", .is_dir = true, .want = true},
             {.rel = "src/builder", .is_dir = true, .want = std::nullopt},
             {.rel = "x/cache_v2", .is_dir = false, .want = true},
             {.rel = "root.txt", .is_dir = false, .want = true},
             {.rel = "a/root.txt", .is_dir = false, .want = std::nullopt},
             {.rel = "docs/a.md", .is_dir = false, .want = true},
             {.rel = "docs/x/a.md", .is_dir = false, .want = std::nullopt},
         }) {
        INFO(r.rel);
        CHECK(rules.match(r.rel, r.is_dir) == r.want);
    }
}

TEST_CASE("walk: a 100k-file tree, many workers and one agree", "[tools][walk][slow]") {
    boost::asio::thread_pool pool(8);
    const TempDir t;
    (void)put(t, ".gitignore", "*.log\ngen/\n");
    std::size_t made = 0;
    for (int a = 0; a < 100; ++a) {
        for (int b = 0; b < 10; ++b) {
            const auto dir = t / std::format("src/m{}/s{}", a, b);
            std::filesystem::create_directories(dir);
            for (int c = 0; c < 100; ++c) {
                // empty: a walk lists names, it reads no file
                const auto file = dir / std::format("f{}.{}", c, c % 10 == 0 ? "log" : "cpp");
                const lol::os::Fd fd{::open(file.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0644)};
                made += fd ? 1U : 0U;
            }
        }
    }
    REQUIRE(made == 100'000);
    auto timed = [&](std::size_t threads) {
        std::size_t hits = 0;
        const auto start = std::chrono::steady_clock::now();
        const auto stats = walk(
            WalkOptions{.root = t.path(),
                        .keep = [](std::string_view rel) { return wildmatch("**/*.cpp", rel); },
                        .pool = pool.get_executor(),
                        .threads = threads},
            [&](const WalkEntry&) {
                ++hits;
                return true;
            });
        const auto ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                .count();
        WARN(std::format("{} thread(s): {} files in {:.0f} ms", threads, stats.files, ms));
        return hits;
    };
    CHECK(timed(1) == 90'000);
    CHECK(timed(0) == 90'000);
}

TEST_CASE("wildmatch: a star in the pattern still matches a name that starts with a star",
          "[tools][walk]") {
    CHECK(wildmatch("*.txt", "*report.txt"));
    CHECK(wildmatch("*.txt", "**.txt"));
    CHECK(wildmatch("a*b", "a*xb"));
    CHECK_FALSE(wildmatch("*.txt", "*report.md"));
}

TEST_CASE("walk: a root with a trailing slash still skips lol's scratch dir", "[tools][walk]") {
    const TempDir t;
    (void)put(t, "src/a.cpp", "x");
    (void)put(t, "tmp/lol/scratch.txt", "x");
    const auto root = t.path().string() + "/";
    CHECK(walked(root, {t.path() / "tmp/lol"}) == std::vector<std::string>{"src/a.cpp"});
    CHECK(walked(root, {t.path().string() + "/tmp/lol/"}) == std::vector<std::string>{"src/a.cpp"});
}

TEST_CASE("walk: a slow callback does not let the helpers list the whole tree ahead of it",
          "[tools][walk][concurrency]") {
    // Proves the bound on the entries held while the callback is busy (without it the helpers held
    // the whole tree). The first file is "scanned" until every helper is stopped by the limit, so
    // the case cannot pass without reaching it, and no clock decides when that is.
    const auto helpers = std::min<std::size_t>(lol::tools::crew_helpers(), 3);
    if (helpers == 0) {
        SKIP("one core: a walk has no helper");
    }
    const TempDir t;
    constexpr std::size_t kDirs = 40;
    constexpr std::size_t kPerDir = 100;
    constexpr std::size_t kAhead = 2000; // half of the tree
    for (std::size_t a = 0; a < kDirs; ++a) {
        const auto dir = t / std::format("d{:03}", a);
        std::filesystem::create_directories(dir);
        for (std::size_t b = 0; b < kPerDir; ++b) {
            std::ofstream(dir / std::format("f{}", b)) << "x";
        }
    }
    // The pool gets its threads with the first file: by then the walk itself has listed the root
    // and the first directory, so the helpers steal from the far end and the walk lists only the
    // directory it needs next, one at a time.
    boost::asio::io_context pool;
    std::vector<std::jthread> threads;
    std::atomic<std::size_t> held_back{0};
    const auto stats =
        walk(WalkOptions{.root = t.path(),
                         .pool = pool.get_executor(),
                         .threads = helpers + 1,
                         .ahead = kAhead,
                         .held_back = &held_back},
             [&](const WalkEntry&) {
                 if (!threads.empty()) {
                     return true;
                 }
                 for (std::size_t i = 0; i < helpers; ++i) {
                     threads.emplace_back([&pool] { pool.run(); });
                 }
                 // Nothing is freed before this returns: each stops once, for good.
                 return lol::test::poll_until([&] { return held_back.load() == helpers; });
             });
    INFO("helpers held back: " << held_back.load() << " of " << helpers);
    REQUIRE(stats.files == kDirs * kPerDir); // else the callback gave up waiting and ended the walk
    CHECK(stats.peak_ahead > kAhead);
    // A lister checks the limit, then lists one directory: each may land one past it.
    CHECK(stats.peak_ahead <= kAhead + ((helpers + 1) * kPerDir));
    CHECK(WalkOptions{}.ahead == kWalkAhead);
}

TEST_CASE("IgnoreRules: `**` after a name is one star, as git documents it", "[tools][walk]") {
    // git 2.52 on; before it `foo**/bar` reached any depth.
    const auto rules = IgnoreRules::parse("/foo**/bar\n");
    CHECK(rules.match("foo/bar", true) == std::optional(true));
    CHECK(rules.match("food/bar", true) == std::optional(true));
    CHECK(rules.match("foobar", true) == std::nullopt);
    CHECK(rules.match("foo/a/bar", true) == std::nullopt);
    const auto below = IgnoreRules::parse("/foo/**/bar\n");
    CHECK(below.match("foo/bar", true) == std::optional(true));
    CHECK(below.match("foo/a/b/bar", true) == std::optional(true));
}

TEST_CASE("IgnoreRules: the spaces git drops from the end of a line", "[tools][walk]") {
    CHECK(IgnoreRules::parse("a\\  \n").match("a ", false) == std::optional(true));
    CHECK(IgnoreRules::parse("a\\\\ \n").match("a\\", false) == std::optional(true)); // was not
    CHECK(IgnoreRules::parse("{a,b}\n").match("{a,b}", false) == std::optional(true));
    CHECK(IgnoreRules::parse("{a,b}\n").match("a", false) == std::nullopt);
}

TEST_CASE("walk: an .ignore file hides like .gitignore and wins over it", "[tools][walk]") {
    // rg reads it, so grep hid what glob listed.
    const TempDir t;
    (void)put(t, ".gitignore", "secret.txt\n");
    (void)put(t, ".ignore", "fixtures/\n!secret.txt\n");
    (void)put(t, "fixtures/huge.json", "x");
    (void)put(t, "secret.txt", "x");
    CHECK(walked(t.path()) == std::vector<std::string>{".gitignore", ".ignore", "secret.txt"});
    (void)put(t, "sub/a.txt", "x");
    (void)put(t, "sub/.ignore", "a.txt\n");
    CHECK(walked(t / "sub") == std::vector<std::string>{".ignore"});
    // And .rgignore over both, wherever they lie.
    (void)put(t, ".rgignore", "secret.txt\n!a.txt\n");
    CHECK(
        walked(t.path()) ==
        std::vector<std::string>{".gitignore", ".ignore", ".rgignore", "sub/.ignore", "sub/a.txt"});
}

TEST_CASE("rules_for: a directory that git ignores is searched without what hides it",
          "[tools][walk]") {
    const TempDir t;
    std::filesystem::create_directories(t / ".git");
    (void)put(t, ".gitignore", "/log/*\n!/log/.keep\ndist/\n");
    (void)put(t, "log/.keep", "");
    (void)put(t, "log/dev.log", "x");
    (void)put(t, "dist/a.js", "x");
    (void)put(t, "dist/sub/b.js", "x");
    (void)put(t, "own/.gitignore", "*\n");
    (void)put(t, "own/a.txt", "x");
    (void)put(t, "src/a.txt", "x");
    std::filesystem::create_directories(t / "empty");
    CHECK(rules_for(t.path()) == Rules::all);
    CHECK(rules_for(t / "src") == Rules::all);
    CHECK(rules_for(t / "empty") == Rules::all);
    CHECK(rules_for(t / "log") == Rules::own);
    CHECK(rules_for(t / "dist") == Rules::own);
    CHECK(rules_for(t / "dist/sub") == Rules::own);
    CHECK(rules_for(t / "own") == Rules::none);
}

TEST_CASE("walk: lol's state stays out under a root named through a link", "[tools][walk]") {
    const TempDir home;
    const TempDir elsewhere;
    const lol::test::ScopedEnv env({{"HOME", home.path().c_str()}});
    (void)put(home, ".lol/config.toml", "key = 1\n");
    (void)put(home, "a.txt", "x");
    std::filesystem::create_directory_symlink(home.path(), elsewhere / "link");
    CHECK(walked(elsewhere / "link") == std::vector<std::string>{"a.txt"});
}

TEST_CASE("walk: every kept file is prepared once, whatever the directory's size",
          "[tools][walk][concurrency]") {
    boost::asio::thread_pool pool(4);
    const TempDir t;
    for (int i = 0; i < 300; ++i) {
        (void)put(t, std::format("big/{}.txt", i), "x");
    }
    (void)put(t, "a/b/c.txt", "x");
    for (const std::size_t threads : {1UZ, 0UZ}) {
        std::atomic<std::size_t> prepared{0};
        std::size_t right = 0;
        const auto stats = walk(WalkOptions{.root = t.path(),
                                            .prepare =
                                                [&prepared](const WalkEntry& e) {
                                                    prepared.fetch_add(1);
                                                    return std::make_shared<std::string>(e.rel);
                                                },
                                            .pool = pool.get_executor(),
                                            .threads = threads},
                                [&](const WalkEntry& e) {
                                    const auto made =
                                        std::static_pointer_cast<std::string>(e.prepared);
                                    if (made && *made == e.rel) {
                                        ++right;
                                    }
                                    return true;
                                });
        CHECK(stats.files == 301);
        CHECK(right == 301);
        CHECK(prepared.load() == 301);
    }
}

TEST_CASE("walk: of the files an ignore file hides, a count and the first five are kept",
          "[tools][walk]") {
    // Every hidden path was held and sorted, to name five: 40,000 `.o` files beside the sources
    // were 40,000 strings.
    boost::asio::thread_pool pool(4);
    const TempDir t;
    std::filesystem::create_directories(t / ".git");
    (void)put(t, ".gitignore", "*.o\n");
    for (int i = 0; i < 400; ++i) {
        (void)put(t, std::format("d{}/{:03}.o", i % 7, i), "x");
    }
    for (const std::size_t threads : {1UZ, 0UZ}) {
        const auto stats = walk(WalkOptions{.root = t.path(),
                                            .name_ignored = true,
                                            .pool = pool.get_executor(),
                                            .threads = threads},
                                [](const WalkEntry&) { return true; });
        CHECK(stats.ignored.count == 400);
        CHECK(stats.ignored.names ==
              std::vector<std::string>{"d0/000.o", "d0/007.o", "d0/014.o", "d0/021.o", "d0/028.o"});
        CHECK(stats.ignored.list() ==
              "d0/000.o, d0/007.o, d0/014.o, d0/021.o, d0/028.o and 395 more");
    }
}

TEST_CASE("walk: the newest files of many are kept, the others only counted", "[tools][walk]") {
    NewestFiles newest(3);
    for (const std::int64_t mtime : {5, 1, 9, 7, 9, 2, 8}) {
        newest.add(std::format("{}-{}", mtime, newest.seen()), mtime);
    }
    CHECK(newest.seen() == 7);
    const auto kept = newest.take();
    REQUIRE(kept.size() == 3);
    CHECK(kept[0].path == "9-2"); // those of one time by path
    CHECK(kept[1].path == "9-4");
    CHECK(kept[2].path == "8-6");
}
