// What Bun, pip and uv install into a worktree goes, and a note or a patched file in the middle of
// it stays. Laid out as the tools do it (tried with Bun 1.5, uv 0.14, pip 26 and virtualenv
// 21, on Linux).
#include "lol/net/digest.hpp"

#include "support/worktree_fixture.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <stop_token>
#include <string>
#include <string_view>

using namespace lol::app;
using namespace lol::app::test;
namespace fs = std::filesystem;

namespace {

using std::chrono::system_clock;

// ---- Bun
// -----------------------------------------------------------------------------------------

constexpr std::string_view kLock = R"({
  "lockfileVersion": 2,
  "workspaces": {
    "": { "name": "shop", "dependencies": { "left-pad": "1.3.0", }, },
    "packages/b": { "name": "@w/b", "bin": "./cli.js", },
  },
  "packages": {
    "@babel/parser": ["@babel/parser@7.24.0", "", { "bin": "./bin/babel-parser.js" }, "sha512-a=="],

    "@w/b": ["@w/b@workspace:packages/b"],

    "left-pad": ["left-pad@1.3.0", "", {}, "sha512-b=="],

    "lp": ["left-pad@1.1.0", "", {}, "sha512-c=="],

    "odd": ["is-odd@3.0.1", "", {}, "sha512-e=="],

    "@w/b/semver": ["semver@5.7.1", "", { "bin": { "semver": "./bin/semver" } }, "sha512-d=="],
  }
}
)";

struct Bun : Kinds {
    Bun() {
        write_file(root / ".gitignore", "node_modules/\n.env\n");
        write_file(root / "bun.lock", std::string{kLock});
        write_file(root / "packages/b/cli.js", "cli\n");
        git.git(root, {"add", "-A"});
        git.git(root, {"commit", "-q", "-m", "bun"});
        git.git(root, {"push", "-q", "origin", "main"});
    }

    // Each worktree's install has a cache of its own: an edit through a hard link changes it.
    fs::path cache(const fs::path& wt) {
        const auto at = dir.path() / "caches" / wt.filename();
        env["BUN_INSTALL_CACHE_DIR"] = at.string();
        return at;
    }

    // The cache's folder of one version, unpacked the way Bun does it.
    static fs::path unpack(const fs::path& cache,
                           const std::string& package,
                           const std::string& version,
                           const std::map<std::string, std::string>& files) {
        const auto at = cache / std::format("{}@{}@@@1", package, version);
        for (const auto& [name, text] : files) {
            write_file(at / name, text);
        }
        fs::create_directories(cache / package);
        fs::create_directory_symlink(at, cache / package / (version + "@@@1"));
        next_tick(cache / package / (version + "@@@1"));
        return at;
    }

    static void put(const fs::path& from, const fs::path& to, fs::copy_options how) {
        fs::create_directories(to);
        fs::copy(from, to, fs::copy_options::recursive | how);
    }

    // node_modules as `bun install` fills it. `how`: hard links (Linux), or copies (a Mac's clones
    // look like them).
    void install(const fs::path& wt, fs::copy_options how) {
        const auto at = cache(wt);
        const auto modules = wt / "node_modules";
        put(unpack(at, "left-pad", "1.3.0", {{"index.js", "pad = 13\n"}, {"perf/x.js", "x\n"}}),
            modules / "left-pad",
            how);
        put(unpack(at, "left-pad", "1.1.0", {{"index.js", "pad = 11\n"}}), modules / "lp", how);
        put(unpack(at, "@babel/parser", "7.24.0", {{"bin/babel-parser.js", "parse\n"}}),
            modules / "@babel/parser",
            how);
        put(unpack(at, "semver", "5.7.1", {{"bin/semver", "semver\n"}}),
            wt / "packages/b/node_modules/semver",
            how);
        link(modules / "@w/b", "../../packages/b");
        link(modules / ".bin/parser", "../@babel/parser/bin/babel-parser.js");
        link(modules / ".bin/b", "../@w/b/cli.js");
        link(wt / "packages/b/node_modules/.bin/semver", "../semver/bin/semver");
    }

    // The same with `--linker=isolated`: packages in a store of their own, links to them.
    void isolated(const fs::path& wt) {
        const auto modules = wt / "node_modules";
        const std::string pad = ".bun/left-pad@1.3.0/node_modules/left-pad";
        const std::string parser = ".bun/@babel+parser@7.24.0/node_modules/";
        const auto at = cache(wt);
        put(unpack(at, "left-pad", "1.3.0", {{"index.js", "pad = 13\n"}}),
            modules / pad,
            fs::copy_options::create_hard_links);
        put(unpack(at, "@babel/parser", "7.24.0", {{"bin/babel-parser.js", "parse\n"}}),
            modules / (parser + "@babel/parser"),
            fs::copy_options::create_hard_links);
        // The store has an alias under the package's own name, which is no key of the lock.
        put(unpack(at, "is-odd", "3.0.1", {{"index.js", "odd\n"}}),
            modules / ".bun/is-odd@3.0.1/node_modules/is-odd",
            fs::copy_options::create_hard_links);
        link(modules / "odd", ".bun/is-odd@3.0.1/node_modules/is-odd");
        link(modules / "left-pad", pad);
        link(modules / "@babel/parser", "../" + parser + "@babel/parser");
        link(modules / ".bin/parser", "../@babel/parser/bin/babel-parser.js");
        link(modules / ".bun/node_modules/left-pad", "../left-pad@1.3.0/node_modules/left-pad");
        link(modules / (parser + ".bin/parser"), "../@babel/parser/bin/babel-parser.js");
        link(modules / "@w/b", "../../packages/b");
    }

    static void link(const fs::path& at, const std::string& to) {
        fs::create_directories(at.parent_path());
        fs::create_symlink(to, at);
    }
};

// ---- Python
// --------------------------------------------------------------------------------------

// As a wheel's RECORD writes it.
std::string record_hash(std::string_view bytes) {
    constexpr std::string_view kDigits =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    unsigned bits = 0;
    unsigned have = 0;
    for (const auto byte : lol::net::sha256_of(bytes)) {
        bits = (bits << 8U) | byte;
        for (have += 8; have >= 6; have -= 6) {
            out += kDigits[(bits >> (have - 6)) & 63U];
        }
    }
    return out + kDigits[(bits << (6 - have)) & 63U];
}

constexpr std::string_view kSite = ".venv/lib/python3.15/site-packages/";

struct Python : Kinds {
    using Files = std::map<std::string, std::string>;

    Python() {
        write_file(root / ".gitignore", ".venv/\ndist/\n.env\n");
        write_file(root / "pyproject.toml", "[project]\nname = \"My.Proj\"\n");
        write_file(root / "requirements/dev.txt", "Flask_Login==0.6 # the login\n");
        git.git(root, {"add", "-A"});
        git.git(root, {"commit", "-q", "-m", "python"});
        git.git(root, {"push", "-q", "origin", "main"});
        environment(root, "0.13.10");
    }

    // An empty environment, as `uv venv` leaves it.
    static void environment(const fs::path& checkout, const std::string& uv) {
        const auto at = checkout / ".venv";
        write_file(at / "pyvenv.cfg",
                   std::format("home = /opt/python-{0}/bin\nuv = {0}\n"
                               "include-system-site-packages = false\nprompt = {1}\n",
                               uv,
                               checkout.filename().string()));
        write_file(at / ".gitignore", "*");
        write_file(at / ".lock", "");
        write_file(at / "bin/activate",
                   std::format("VIRTUAL_ENV='{}'\nPS1='({}) '\nexport VIRTUAL_ENV\n",
                               fs::canonical(at).string(),
                               checkout.filename().string()));
        fs::create_symlink(std::format("/opt/python-{}/bin/python3.15", uv), at / "bin/python");
        fs::create_symlink("python", at / "bin/python3");
        fs::create_directories(checkout / kSite);
        fs::create_symlink("lib", at / "lib64");
    }

    // The package `dist` (`click-8.1.7`), its files relative to site-packages. `more`: lines of its
    // RECORD.
    static void package(const fs::path& wt,
                        const std::string& dist,
                        Files files,
                        const std::string& more = {}) {
        const auto info = dist + ".dist-info/";
        files[info + "INSTALLER"] = "uv";
        std::string record;
        for (const auto& [name, text] : files) {
            write_file(wt / kSite / name, text);
            record += std::format("{},sha256={},{}\n",
                                  name.contains(',') ? '"' + name + '"' : name,
                                  record_hash(text),
                                  text.size());
        }
        write_file(wt / kSite / info / "RECORD", record + info + "RECORD,,\n" + more);
    }

    static void click(const fs::path& wt) {
        environment(wt, "0.14.0");
        package(wt,
                "click-8.1.7",
                {{"click/core.py", "ANSWER = 1\n"}, {"click/py.typed", ""}, {"a,b.txt", "ab\n"}},
                "click/__pycache__/core.cpython-315.pyc,,\r\n");
        write_file(wt / kSite / "click/__pycache__/core.cpython-315.pyc", "compiled");
    }

    // The project itself, as `uv sync` puts it there.
    static Files project(const fs::path& from, std::string_view how) {
        return {
            {"my_proj.pth", from.string() + "/src\n"},
            {std::string("../../../bin") + "/myproj", "#!" + from.string() + "/.venv/bin/python\n"},
            {"my_proj-0.1.0.dist-info/REQUESTED", ""},
            {"my_proj-0.1.0.dist-info/direct_url.json",
             std::format(R"({{"url":"file://{}","dir_info":{}}})", from.string(), how)}};
    }
};

} // namespace

TEST_CASE("app: what Bun installed goes, the cache it came from stays as it is",
          "[app][worktree]") {
    Bun t;
    if (!tells_births(t.root)) {
        SKIP("this filesystem does not say when a file was made");
    }
    SECTION("hard links") {
        t.goes([&](const fs::path& wt) { t.install(wt, fs::copy_options::create_hard_links); });
    }
    SECTION("copies") {
        t.goes([&](const fs::path& wt) { t.install(wt, fs::copy_options::none); });
    }
    SECTION("the isolated layout") {
        t.goes([&](const fs::path& wt) { t.isolated(wt); });
    }
    CHECK(slurp(t.cache("goes") / "left-pad@1.3.0@@@1/index.js") == "pad = 13\n");
}

TEST_CASE("app: a patched package or a note in what Bun installed stays", "[app][worktree]") {
    Bun t;
    if (!tells_births(t.root)) {
        SKIP("this filesystem does not say when a file was made");
    }
    const Bun::Make linked = [&](const fs::path& wt) {
        t.install(wt, fs::copy_options::create_hard_links);
    };
    const Bun::Make copied = [&](const fs::path& wt) { t.install(wt, fs::copy_options::none); };
    const std::string pad = "node_modules/left-pad/index.js";

    // The trap: one file, two names. The cache has the edit too, and the same bytes prove nothing.
    t.stays("inplace", linked, [&](const fs::path& wt) { patch(wt / pad); }, pad);
    CHECK(slurp(t.dir.path() / "caches/inplace/left-pad@1.3.0@@@1/index.js")
              .ends_with("patched by hand\n"));
    t.stays(
        "oldtime", // as `cp -p` writes over it
        linked,
        [&](const fs::path& wt) {
            patch(wt / pad);
            write_time(wt / pad, system_clock::now() - std::chrono::hours{99});
        },
        pad);
    t.stays(
        "copied", // out of a cache that another checkout's edit went into
        [&](const fs::path& wt) {
            copied(wt);
            patch(t.cache(wt) / "left-pad@1.3.0@@@1/index.js");
        },
        [&](const fs::path& wt) { patch(wt / pad); },
        pad);
    t.stays(
        "replaced", // the same size, so only its bytes tell
        linked,
        [&](const fs::path& wt) {
            write_file(wt / "mine.js", "pad = 99\n");
            fs::rename(wt / "mine.js", wt / pad);
        },
        pad);
    const auto noted = [](const std::string& rel) {
        return [rel](const fs::path& wt) { write_file(wt / rel, "mine\n"); };
    };
    t.stays("noted", linked, noted("node_modules/left-pad/NOTES"), "node_modules/left-pad/NOTES");
    t.stays("beside", linked, noted("node_modules/NOTES"), "node_modules/NOTES");
    t.stays(
        "unnamed", // by the lock
        linked,
        [&](const fs::path& wt) {
            Bun::put(Bun::unpack(t.cache(wt), "is-even", "1.0.0", {{"index.js", "even\n"}}),
                     wt / "node_modules/is-even",
                     fs::copy_options::create_hard_links);
        },
        "node_modules/is-even/index.js");
    t.stays(
        "aliased", // a link no install made
        linked,
        [](const fs::path& wt) { Bun::link(wt / "node_modules/.bin/p", "../left-pad/index.js"); },
        "node_modules/.bin/p");
    t.stays(
        "linkedout",
        linked,
        [](const fs::path& wt) { Bun::link(wt / "node_modules/mine", "/somewhere/else"); },
        "node_modules/mine");
    t.stays(
        "emptied", // the cache: nothing to look the files up in
        linked,
        [&](const fs::path& wt) { fs::remove_all(t.cache(wt)); },
        "node_modules/");
}

TEST_CASE("app: without its lockfile in the commit nothing brings Bun's packages back",
          "[app][worktree]") {
    Bun t;
    t.git.git(t.root, {"rm", "-q", "bun.lock"});
    t.git.git(t.root, {"commit", "-q", "-m", "no lock"});
    t.git.git(t.root, {"push", "-q", "origin", "main"});
    t.stays(
        "nolock",
        [&](const fs::path& wt) { t.install(wt, fs::copy_options::create_hard_links); },
        [](const fs::path&) {},
        "node_modules/");
}

TEST_CASE("app: a virtual environment goes when a hash or the main checkout vouches for each file",
          "[app][worktree]") {
    Python t;
    // The hash of a real RECORD's INSTALLER.
    REQUIRE(record_hash("pip\n") == "zuuue4knoyJ-UwPPXg8fezS7VCrXJQrAP7zeNuwvFQg");
    t.goes([](const fs::path& wt) {
        Python::click(wt); // came with another package
        Python::package(wt,
                        "flask_login-0.6.0",
                        {{"flask_login/__init__.py", "login\n"},
                         {"flask_login-0.6.0.dist-info/REQUESTED", ""}});
        Python::package(
            wt, "pip-26.3.1", {{"pip/x.py", "pip\n"}, {"pip-26.3.1.dist-info/REQUESTED", ""}});
        Python::package(
            wt, "my_proj-0.1.0", Python::project(fs::canonical(wt), R"({"editable":true})"));
        write_file(wt / kSite / "pip/__pycache__/x.cpython-315.pyc", "compiled");
    });
}

TEST_CASE("app: a patched module, a note or a setting in a virtual environment stays",
          "[app][worktree]") {
    Python t;
    const auto site = std::string{kSite};
    const auto noted = [](const std::string& rel) {
        return [rel](const fs::path& wt) { write_file(wt / rel, "mine\n"); };
    };
    const auto added = [](const std::string& rel, const std::string& line) {
        return [rel, line](const fs::path& wt) {
            std::ofstream(wt / rel, std::ios::app) << line << '\n';
        };
    };
    const auto installed = [](const std::string& dist, const Python::Files& files) {
        return [dist, files](const fs::path& wt) { Python::package(wt, dist, files); };
    };
    const Python::Make samesize = [&](const fs::path& wt) {
        write_file(wt / kSite / "click/core.py", "ANSWER = 2\n");
    };
    t.stays("patched", Python::click, samesize, site + "click/core.py");
    t.stays("noted", Python::click, noted(site + "click/NOTES"), site + "click/NOTES");
    t.stays("compiled",
            Python::click,
            noted(site + "click/__pycache__/gone.cpython-315.pyc"),
            site + "click/__pycache__/gone.cpython-315.pyc");
    t.stays("exported",
            Python::click,
            added(".venv/bin/activate", "export TOKEN=mine"),
            ".venv/bin/activate");
    t.stays("setting",
            Python::click,
            added(".venv/pyvenv.cfg", "include-system-site-packages = true"),
            ".venv/pyvenv.cfg");
    t.stays("script", Python::click, noted(".venv/bin/deploy"), ".venv/bin/deploy");
    t.stays("record",
            Python::click,
            added(site + "click-8.1.7.dist-info/RECORD", "remember this"),
            site);
    // Asked for by name, and nothing in the commit does.
    t.stays("byhand",
            Python::click,
            installed("ipython-9.0.0",
                      {{"ipython/x.py", "x\n"}, {"ipython-9.0.0.dist-info/REQUESTED", ""}}),
            site + "ipython");
    // Built from what was in a folder that day.
    t.stays(
        "folder",
        Python::click,
        [](const fs::path& wt) {
            Python::package(wt, "my_proj-0.1.0", Python::project(fs::canonical(wt), "{}"));
        },
        ".venv/");
    t.stays(
        "elsewhere",
        Python::click,
        [](const fs::path& wt) {
            Python::package(
                wt, "my_proj-0.1.0", Python::project("/somewhere/else", R"({"editable":true})"));
        },
        ".venv/");
    // Nothing is read as long as a name is enough: `.venv/` comes first, and is not to blame.
    t.stays(
        "unread",
        Python::click,
        [&](const fs::path& wt) {
            samesize(wt);
            write_file(wt / "dist/app.js", "built\n");
        },
        "dist/app.js");
    fs::remove_all(t.root / ".venv");
    t.stays("alone", Python::click, [](const fs::path&) {}, ".venv/");
}

TEST_CASE("app: a look through a worktree that lol's end cuts short moves nothing",
          "[app][worktree]") {
    Python t;
    const auto wt = t.worktree("half");
    Python::click(wt);
    t.land(wt);
    std::stop_source ended;
    ended.request_stop();
    const auto r = t.prune({.stop = ended.get_token(), .now = t.moved});
    CHECK(t.kept_why(r, wt) == "lol ended while it looked through it");
    CHECK(t.prune({.now = t.moved}).quarantined.size() == 1);
}

TEST_CASE("app: a virtual environment whose emptying was cut short goes on the next day",
          "[app][worktree]") {
    Python t;
    const auto wt = t.worktree("cut");
    Python::click(wt);
    Python::package(
        wt, "my_proj-0.1.0", Python::project(fs::canonical(wt), R"({"editable":true})"));
    const auto at = t.trash(wt);
    // What goes first is gone: the sources git has, then some of the packages' own files.
    fs::remove(at / "pyproject.toml");
    fs::remove(at / kSite / "click/core.py");
    fs::remove(at / kSite / "my_proj-0.1.0.dist-info/direct_url.json");
    fs::remove(at / kSite / "my_proj-0.1.0.dist-info/REQUESTED");
    const auto r = t.prune({.now = t.next_day});
    INFO(t.kept_why(r, at));
    CHECK(t.gone(r, at));
}
