#include "lol/tools/builtin.hpp"

#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <stop_token>
#include <string>
#include <thread>

using lol::test::put;
using lol::test::ToolHarness;
using namespace lol::tools;

namespace {

void touch(const std::filesystem::path& p, int minutes_ago) {
    std::filesystem::last_write_time(
        p, std::filesystem::file_time_type::clock::now() - std::chrono::minutes(minutes_ago));
}

} // namespace

TEST_CASE("glob: a path that is not a directory is an error", "[tools][glob]") {
    ToolHarness h;
    (void)put(h.dir, "file.txt", "x");
    auto r = h.call(glob_tool(), {{"pattern", "*"}, {"path", "file.txt"}});
    CHECK(r.is_error);
    r = h.call(glob_tool(), {{"pattern", "*"}, {"path", "missing"}});
    CHECK(r.is_error);
}

TEST_CASE("glob: a brace pattern past the budget is an error", "[tools][glob]") {
    ToolHarness h;
    std::string pattern;
    for (int i = 0; i < 12; ++i) {
        pattern += "{a,b}";
    }
    const auto r = h.call(glob_tool(), {{"pattern", pattern}});
    CHECK(r.is_error);
    CHECK(r.content.find("brace alternatives") != std::string::npos);
}

TEST_CASE("glob: a link to a directory that the pattern names is followed, no other",
          "[tools][glob]") {
    // Failure first: "no files match lsrc/**", where `path: "lsrc"` and grep's rg list them.
    ToolHarness h;
    const lol::test::TempDir outside;
    touch(put(h.dir, "src/x.ts", "x"), 1);
    touch(put(h.dir, "src/deep/y.ts", "x"), 2);
    touch(put(outside, "z.ts", "x"), 3);
    std::filesystem::create_directory_symlink("src", h.dir / "lsrc");
    std::filesystem::create_directory_symlink("..", h.dir / "src/up");
    std::filesystem::create_directory_symlink(outside.path(), h.dir / "out");
    std::filesystem::create_directory_symlink("nowhere", h.dir / "broken");
    const auto glob = [&h](std::string_view pattern) {
        return h.call(glob_tool(), {{"pattern", pattern}}).content;
    };
    CHECK(glob("lsrc/**") == "lsrc/x.ts\nlsrc/deep/y.ts");
    CHECK(glob("lsrc") == "lsrc/x.ts\nlsrc/deep/y.ts");
    CHECK(glob("lsrc/deep/*.ts") == "lsrc/deep/y.ts");
    CHECK(glob("{lsrc,none}/*.ts") == "lsrc/x.ts");
    CHECK(glob("src/up/src/*.ts") == "src/up/src/x.ts"); // round by name, as far as it is named
    CHECK(glob("out/*.ts") == "out/z.ts");
    CHECK(glob("broken/**") == "no files match broken/**");
    // One it only meets leads out of the tree, or round in a circle.
    CHECK(glob("**/*.ts") == "src/x.ts\nsrc/deep/y.ts");
    CHECK(glob("src/up/**/*.ts") == "src/up/src/x.ts\nsrc/up/src/deep/y.ts");
}

TEST_CASE("glob: `..` is the parent of what a link leads to", "[tools][glob]") {
    // By its letters `alias/..` was the root, whose files were listed.
    ToolHarness h;
    const lol::test::TempDir outside;
    (void)put(h.dir, "a.txt", "x");
    (void)put(h.dir, "real/b.txt", "x");
    (void)put(h.dir, "real/sub/c.txt", "x");
    (void)put(outside, "sub/d.txt", "x");
    (void)put(outside, "e.txt", "x");
    std::filesystem::create_directory_symlink("real/sub", h.dir / "alias");
    std::filesystem::create_directory_symlink(outside / "sub", h.dir / "out");
    const auto glob = [&h](std::string_view pattern, std::string_view path = ".") {
        return h.call(glob_tool(), {{"pattern", pattern}, {"path", path}}).content;
    };
    CHECK(glob("alias/../*.txt") == "real/b.txt");
    CHECK(glob(".//alias/./../*.txt") == "real/b.txt");
    CHECK(glob("{alias/../*.txt,alias/*.txt}").contains("real/b.txt"));
    CHECK(glob("alias/../sub/*.txt") == "real/sub/c.txt");
    CHECK(glob("../*.txt", "alias") == "real/b.txt");
    CHECK(glob("out/../*.txt") == (outside / "e.txt").string());
    CHECK(glob("real/../*.txt") == "a.txt");
    CHECK(glob("real/sub/../*.txt") == "real/b.txt");
    CHECK(glob("../*.txt", "real") == "a.txt");
    CHECK(glob("none/../*.txt") == "no files match none/../*.txt");
}

TEST_CASE("glob: a link that is named shows nothing a walk leaves out", "[tools][glob]") {
    ToolHarness h;
    const lol::test::ScopedEnv home({{"HOME", h.dir.path().c_str()}});
    (void)put(h.dir, ".gitignore", "data/\n");
    (void)put(h.dir, ".lol/config.toml", "key = \"sk-test\"\n");
    (void)put(h.dir, "tmp/lol/out/1.txt", "x");
    (void)put(h.dir, "a.txt", "x");
    std::filesystem::create_directory_symlink(".lol", h.dir / "state");
    std::filesystem::create_directory_symlink(".lol/logs", h.dir / "logs");
    std::filesystem::create_directory_symlink(".", h.dir / "self");
    std::filesystem::create_directory_symlink("tmp", h.dir / "data");
    std::filesystem::create_directories(h.dir / ".lol/logs");
    (void)put(h.dir, ".lol/logs/lol.log", "x");
    const auto glob = [&h](std::string_view pattern) {
        return h.call(glob_tool(), {{"pattern", pattern}}).content;
    };
    CHECK(glob("state/**") == "no files match state/**");
    CHECK(glob("logs/**") == "no files match logs/**");
    CHECK(glob("self/**/*.{txt,toml,log}") == "self/a.txt");
    CHECK(glob("data/**") == "no files match data/**\n[not listed, .gitignore hides it: data/]");
}

TEST_CASE("glob: a literal prefix inside an ignored directory matches nothing", "[tools][glob]") {
    ToolHarness h;
    std::filesystem::create_directories(h.dir / ".git");
    (void)put(h.dir, ".gitignore", "gen/\n");
    (void)put(h.dir, "gen/out.ts", "x");
    (void)put(h.dir, "src/a.ts", "x");
    CHECK(h.call(glob_tool(), {{"pattern", "gen/*.ts"}}).content ==
          "no files match gen/*.ts\n[not listed, .gitignore hides it: gen/]");
    CHECK(h.call(glob_tool(), {{"pattern", "**/*.ts"}}).content == "src/a.ts");
}

TEST_CASE("glob: no match says so", "[tools][glob]") {
    ToolHarness h;
    const auto r = h.call(glob_tool(), {{"pattern", "**/*.nothing"}});
    CHECK_FALSE(r.is_error);
    CHECK(r.content == "no files match **/*.nothing");
}

TEST_CASE("glob: newest first, cwd-relative, gitignore and prunes honoured", "[tools][glob]") {
    ToolHarness h;
    touch(put(h.dir, "src/old.ts", "x"), 30);
    touch(put(h.dir, "src/api/new.ts", "x"), 1);
    touch(put(h.dir, "src/api/mid.tsx", "x"), 10);
    (void)put(h.dir, "src/api/skip.js", "x");
    (void)put(h.dir, "node_modules/dep/index.ts", "x");
    (void)put(h.dir, ".gitignore", "gen/\n");
    (void)put(h.dir, "gen/out.ts", "x");
    (void)put(h.dir, ".git/hooks/x.ts", "x");
    (void)put(h.dir, "tmp/lol/out/x.ts", "x");

    auto r = h.call(glob_tool(), {{"pattern", "**/*.{ts,tsx}"}});
    CHECK(r.content == "src/api/new.ts\nsrc/api/mid.tsx\nsrc/old.ts");

    // `*` stays in one directory; the walk starts at the literal prefix
    r = h.call(glob_tool(), {{"pattern", "src/api/*.ts"}});
    CHECK(r.content == "src/api/new.ts");
    r = h.call(glob_tool(), {{"pattern", "*.ts"}, {"path", "src"}});
    CHECK(r.content == "src/old.ts");

    // an explicit prefix inside a pruned dir is honoured
    r = h.call(glob_tool(), {{"pattern", "node_modules/dep/*.ts"}});
    CHECK(r.content == "node_modules/dep/index.ts");
}

TEST_CASE("glob: caps at 500 and says how many more", "[tools][glob]") {
    ToolHarness h;
    for (int i = 0; i < 503; ++i) {
        (void)put(h.dir, "many/f" + std::to_string(i) + ".txt", "");
    }
    const auto r = h.call(glob_tool(), {{"pattern", "many/*.txt"}});
    CHECK(
        r.content.ends_with("\n3 more; narrow the pattern (a directory prefix, an extension) or "
                            "search inside one: glob {pattern: \"many/*.txt\", path: \"<dir>\"}"));
}

TEST_CASE("glob: a directory symlink loop is not followed", "[tools][glob]") {
    ToolHarness h;
    (void)put(h.dir, "a/x.txt", "x");
    std::filesystem::create_directory_symlink(h.dir.path(), h.dir / "a/loop");
    const auto r = h.call(glob_tool(), {{"pattern", "**/*.txt"}});
    CHECK(r.content == "a/x.txt");
}

TEST_CASE("glob: outside a repo, a literal prefix honours the base's .gitignore", "[tools][glob]") {
    ToolHarness h; // a temp dir: no .git above it
    (void)put(h.dir, ".gitignore", "gen/\n");
    (void)put(h.dir, "gen/out.ts", "x");
    (void)put(h.dir, "src/a.ts", "x");
    CHECK(h.call(glob_tool(), {{"pattern", "**/*.ts"}}).content == "src/a.ts");
    CHECK(h.call(glob_tool(), {{"pattern", "gen/*.ts"}}).content ==
          "no files match gen/*.ts\n[not listed, .gitignore hides it: gen/]");
}

TEST_CASE("glob: brace alternatives share one walk that enters only their prefixes",
          "[tools][glob]") {
    ToolHarness h;
    touch(put(h.dir, "src/a.cpp", "x"), 3);
    touch(put(h.dir, "tests/b_test.cpp", "x"), 2);
    touch(put(h.dir, "docs/c.cpp", "x"), 1);
    touch(put(h.dir, "src/deep/d.hpp", "x"), 4);
    const auto r = h.call(glob_tool(), {{"pattern", "{src/**/*.{cpp,hpp},tests/*_test.cpp}"}});
    CHECK(r.content == "tests/b_test.cpp\nsrc/a.cpp\nsrc/deep/d.hpp");
    // the same file named by two alternatives is listed once
    CHECK(h.call(glob_tool(), {{"pattern", "{src/a.cpp,**/a.cpp}"}}).content == "src/a.cpp");
}

TEST_CASE("glob: a tracked build/ is listed, an untracked dist/ is pruned and said",
          "[tools][glob]") {
    ToolHarness h;
    (void)put(h.dir, "build/gen.cpp", "x");
    (void)put(h.dir, "dist/out.cpp", "x");
    (void)put(h.dir, "src/a.cpp", "x");
    REQUIRE_FALSE(
        h.call(bash_tool(), {{"command", "git init -q && git add build/gen.cpp src/a.cpp"}})
            .is_error);
    const auto r = h.call(glob_tool(), {{"pattern", "**/*.cpp"}});
    INFO(r.content);
    CHECK(r.content.find("build/gen.cpp") != std::string::npos);
    CHECK(r.content.find("dist/out.cpp") == std::string::npos);
    CHECK(r.content.find("[1 dirs pruned: dist") != std::string::npos);
    // named as the prefix, the untracked dir is walked
    CHECK(h.call(glob_tool(), {{"pattern", "dist/*.cpp"}}).content == "dist/out.cpp");
    // ... also beside an alternative that covers everything
    const auto mixed = h.call(glob_tool(), {{"pattern", "{dist/*.cpp,*.hpp}"}});
    INFO(mixed.content);
    CHECK(mixed.content.find("dist/out.cpp") != std::string::npos);
}

TEST_CASE("glob: errors and empty results name the call to try next", "[tools][glob]") {
    ToolHarness h;
    (void)put(h.dir, "src/deep/a.ts", "x");
    auto r = h.call(glob_tool(), {{"pattern", "*.ts"}, {"path", "srx"}});
    CHECK(r.is_error);
    CHECK(r.content == "srx: not a directory; did you mean path \"src\"?");
    r = h.call(glob_tool(), {{"pattern", "*.ts"}});
    CHECK(r.content == "no files match *.ts\n[in subdirectories too: glob {pattern: \"**/*.ts\"}]");
}

TEST_CASE("glob: lol's own state dir is never listed (HOME as the repo)", "[tools][glob]") {
    // GX10: a dotfiles repo at $HOME walked into ~/.lol (lol.db, locks, logs, config.toml).
    ToolHarness h;
    const lol::test::ScopedEnv home({{"HOME", h.dir.path().c_str()}});
    (void)put(h.dir, ".lol/config.toml", "key = \"sk-test\"\n");
    (void)put(h.dir, ".lol/logs/lol.log", "x\n");
    (void)put(h.dir, ".bashrc", "x\n");
    CHECK(h.call(glob_tool(), {{"pattern", "**/*"}}).content == ".bashrc");
}

TEST_CASE("glob: a name that is not text is listed quoted, one path per line",
          "[tools][glob][linux]") {
#if !defined(__linux__)
    SKIP("macOS takes no name that is not UTF-8");
#endif
    // GX3: `bad\xff\xfe.txt` went raw into the next request (not UTF-8: refused). GX4: a name
    // with a newline printed as two paths.
    ToolHarness h;
    touch(put(h.dir, std::string("bad\xff\xfe.txt"), "x"), 3);
    touch(put(h.dir, "new\nline.txt", "x"), 2);
    touch(put(h.dir, "café.txt", "x"), 1);
    const auto r = h.call(glob_tool(), {{"pattern", "*.txt"}});
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content == "café.txt\n"
                       "\"new\\nline.txt\"\n"
                       "\"bad\\xff\\xfe.txt\"\n"
                       "[a quoted name holds bytes that are not text, written as C escapes: bash "
                       "reads it as $'new\\nline.txt']");
}

TEST_CASE("glob: a checkout git refuses as another user's is walked, and said", "[tools][glob]") {
    // FT8: "dubious ownership" (a mounted checkout in a container) failed glob and grep.
    ToolHarness h;
    REQUIRE_FALSE(h.call(bash_tool(), {{"command", "git init -q"}}).is_error);
    (void)put(h.dir, ".gitignore", "gen/\n");
    (void)put(h.dir, "gen/x.ts", "x");
    (void)put(h.dir, "src/a.ts", "x");
    // GIT_CONFIG_*: a machine-wide `safe.directory = *` (CI runners) would let git trust it anyway.
    const lol::test::ScopedEnv other({{"GIT_TEST_ASSUME_DIFFERENT_OWNER", "1"},
                                      {"GIT_CONFIG_NOSYSTEM", "1"},
                                      {"GIT_CONFIG_GLOBAL", "/dev/null"}});
    const auto r = h.call(glob_tool(), {{"pattern", "**/*.ts"}});
    REQUIRE_FALSE(r.is_error);
    CHECK(r.content == "src/a.ts");
    const auto said = h.agent.reminders->drain();
    REQUIRE_FALSE(said.empty());
    CHECK(said.front().find("safe.directory") != std::string::npos);
}

TEST_CASE("glob: a linked worktree honours the repository's info/exclude", "[tools][glob]") {
    // FT32: in a linked worktree `.git` is a file, so info/exclude was never read. A real linked
    // worktree: its `.git` names its own git dir, whose `commondir` leads to the main repository's.
    ToolHarness h;
    // Three calls: a commit runs alone (the commit guard).
    for (const char* step :
         {"git init -q main",
          "git -C main -c user.name=t -c user.email=t@example.com commit -q --allow-empty -m init",
          "git -C main worktree add -q ../wt"}) {
        const auto made = h.call(bash_tool(), {{"command", step}});
        INFO(step << ": " << made.content);
        REQUIRE_FALSE(made.is_error);
    }
    (void)put(h.dir, "main/.git/info/exclude", "secret.txt\n");
    (void)put(h.dir, "wt/secret.txt", "x");
    (void)put(h.dir, "wt/a.txt", "x");
    CHECK(h.call(glob_tool(), {{"pattern", "*.txt"}, {"path", (h.dir / "wt").string()}}).content ==
          "wt/a.txt");
}

TEST_CASE("glob: an absolute pattern is not looked up under the root", "[tools][glob]") {
    // With a directory of the same path below the root, the file it names became `<file>/**`.
    ToolHarness h;
    (void)put(h.dir, "out", "x");
    const auto file = (h.dir / "out").string();
    (void)put(h.dir, file.substr(1) + "/inner.txt", "x");
    const auto r = h.call(lol::tools::glob_tool(), {{"pattern", file}});
    INFO(r.content);
    CHECK_FALSE(r.is_error);
    CHECK(r.content.starts_with("out"));
    CHECK_FALSE(r.content.contains("inner.txt"));
}

TEST_CASE("glob: a file .gitignore hides is no \"there is none\"", "[tools][glob]") {
    ToolHarness h;
    std::filesystem::create_directories(h.dir / ".git");
    (void)put(h.dir, ".gitignore", ".env*\n!.env.example\n");
    (void)put(h.dir, ".env.example", "x");
    (void)put(h.dir, "api/.env.local", "x");
    CHECK(h.call(glob_tool(), {{"pattern", "**/.env.local"}}).content ==
          "no files match **/.env.local\n[not listed, .gitignore hides it: api/.env.local]");
    CHECK(h.call(glob_tool(), {{"pattern", "**/.env*"}}).content == ".env.example");
    for (int i = 0; i < 9; ++i) {
        (void)put(h.dir, std::format("box{}/.env.box", i), "x");
    }
    CHECK(h.call(glob_tool(), {{"pattern", "**/.env.box"}}).content ==
          "no files match **/.env.box\n[not listed, .gitignore hides it: box0/.env.box, "
          "box1/.env.box, box2/.env.box, box3/.env.box, box4/.env.box and 4 more]");
}

TEST_CASE("glob: a directory in brackets is found by its name", "[tools][glob]") {
    // `app/[slug]/page.tsx` was the class of s, l, u and g: "no files match" a path that was there.
    ToolHarness h;
    touch(put(h.dir, "app/[slug]/page.tsx", "x"), 2);
    touch(put(h.dir, "app/s/page.tsx", "x"), 1);
    const auto found = [&h](const char* pattern) {
        return h.call(glob_tool(), {{"pattern", pattern}}).content;
    };
    CHECK(found("app/[slug]/page.tsx") == "app/[slug]/page.tsx");
    CHECK(found("app/[slug]/**") == "app/[slug]/page.tsx");
    CHECK(found("**/[slug]/*.tsx") == "app/s/page.tsx\napp/[slug]/page.tsx");
    CHECK(found("app/[rs]/*.tsx") == "app/s/page.tsx"); // no such directory: a class
    CHECK(found("app/[slug]/*.css") == "no files match app/[slug]/*.css");
}

TEST_CASE("glob: a tracked file that an ignore rule hides is named when nothing matches",
          "[tools][glob]") {
    // Failure first: in a directory the walk never enters, it was "no files match" and no word
    // more.
    ToolHarness h;
    (void)put(h.dir, ".gitignore", "/conf/\n");
    (void)put(h.dir, "conf/app.example.yml", "x");
    (void)put(h.dir, "conf/app.yml", "x");
    REQUIRE_FALSE(
        h.call(bash_tool(), {{"command", "git init -q && git add -f conf/app.example.yml"}})
            .is_error);
    CHECK(h.call(glob_tool(), {{"pattern", "**/app*.yml"}}).content ==
          "no files match **/app*.yml\n[not listed, .gitignore hides it: conf/app.example.yml]");
    std::filesystem::remove(h.dir / "conf/app.example.yml"); // in the index alone: no file
    CHECK(h.call(glob_tool(), {{"pattern", "**/app*.yml"}}).content ==
          "no files match **/app*.yml");
}

TEST_CASE("glob: a repository in the tree goes by its own ignore files", "[tools][glob]") {
    // A submodule's files were hidden by the rules of the repository around it, which git never
    // asks there.
    ToolHarness h;
    (void)put(h.dir, ".git/HEAD", "ref: refs/heads/main\n");
    (void)put(h.dir, ".gitignore", "*.gen.c\n");
    (void)put(h.dir, "a.gen.c", "x");
    (void)put(h.dir, "sub/.git/HEAD", "ref: refs/heads/main\n");
    (void)put(h.dir, "sub/.git/info/exclude", "mine.c\n");
    (void)put(h.dir, "sub/.gitignore", "out.c\n");
    for (const auto* name : {"sub/b.gen.c", "sub/mine.c", "sub/out.c", "sub/src/mine.c"}) {
        (void)put(h.dir, name, "x");
    }
    CHECK(h.call(glob_tool(), {{"pattern", "**/*.c"}}).content == "sub/b.gen.c");
    // What the search tools are told holds in every repository below.
    (void)put(h.dir, ".ignore", "b.*\n");
    CHECK(h.call(glob_tool(), {{"pattern", "**/*.c"}}).content.starts_with("no files match"));
}

TEST_CASE("glob: a pattern outside the path is listed from its own root", "[tools][glob]") {
    ToolHarness h;
    touch(put(h.dir, "a/in.ts", "x"), 3);
    touch(put(h.dir, "b/out.ts", "x"), 2);
    touch(put(h.dir, "a/new.ts", "x"), 1);
    CHECK(h.call(glob_tool(), {{"pattern", "../b/*.ts"}, {"path", "a"}}).content == "b/out.ts");
    // Two walks meet the files of `a`: each is listed, and counted, once.
    CHECK(h.call(glob_tool(), {{"pattern", "{../**/*.ts,*.ts}"}, {"path", "a"}}).content ==
          "a/new.ts\nb/out.ts\na/in.ts");
}

TEST_CASE("glob: a file saved between two walks is listed once", "[tools][glob]") {
    // With another time in each walk its two entries were not side by side, and both stayed.
    ToolHarness h;
    const auto saved = put(h.dir, "a/in.ts", "x");
    touch(put(h.dir, "b/out.ts", "x"), 5);
    const std::jthread saving([&saved](const std::stop_token& stop) {
        for (int minutes = 1; !stop.stop_requested(); minutes = 10 - minutes) {
            touch(saved, minutes);
        }
    });
    for (int i = 0; i < 40; ++i) {
        const auto r =
            h.call(glob_tool(), {{"pattern", "{../**/*.ts,*.ts}"}, {"path", "a"}}).content;
        CHECK((r == "a/in.ts\nb/out.ts" || r == "b/out.ts\na/in.ts"));
    }
}

TEST_CASE("glob: a directory named as the path is listed, whatever hides it", "[tools][glob]") {
    // Rails ignores `/log/*`, a build ignores `dist/`: "no files" was the answer to both.
    ToolHarness h;
    std::filesystem::create_directories(h.dir / ".git");
    (void)put(h.dir, ".gitignore", "/log/*\n!/log/.keep\ndist/\n*.map\n");
    (void)put(h.dir, "log/.keep", "");
    touch(put(h.dir, "log/dev.log", "x"), 1);
    touch(put(h.dir, "dist/a.map", "x"), 1);
    touch(put(h.dir, "src/a.map", "x"), 1);
    touch(put(h.dir, "src/a.ts", "x"), 1);
    CHECK(h.call(glob_tool(), {{"pattern", "*.log"}, {"path", "log"}}).content == "log/dev.log");
    CHECK(h.call(glob_tool(), {{"pattern", "**"}, {"path", "dist"}}).content == "dist/a.map");
    // one that git does not ignore keeps its rules
    CHECK(h.call(glob_tool(), {{"pattern", "**"}, {"path", "src"}}).content == "src/a.ts");
}
