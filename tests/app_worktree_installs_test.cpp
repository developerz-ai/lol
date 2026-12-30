// What Bun, pip and uv install into a worktree goes, and a note or a patched file in the middle of
// it stays. Laid out as the tools do it (tried with Bun 1.5, uv 0.14 and pip 26, on Linux).
#include "lol/net/digest.hpp"
#include "lol/update/release.hpp"

#include "support/worktree_fixture.hpp"
#include <sys/stat.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>

using namespace lol::app;
using namespace lol::app::test;
namespace fs = std::filesystem;

namespace {

using std::chrono::system_clock;

// ---- Bun ---------------------------------------------------------------------------------------

constexpr std::string_view kLock = R"({
  "lockfileVersion": 2,
  "workspaces": {
    "": { "name": "shop", "dependencies": { "left-pad": "1.3.0", }, },
    "packages/b": { "name": "@w/b", "bin": "./cli.js", },
  },
  "packages": {
    "@babel/parser": ["@babel/parser@7.24.0", "", { "bin": { "parser": "./bin/babel-parser.js" } }, "sha512-a=="],

    "@esbuild/darwin-arm64": ["@esbuild/darwin-arm64@0.25.0", "", { "os": "darwin", "cpu": "arm64" }, "sha512-g=="],

    "@esbuild/linux-arm64": ["@esbuild/linux-arm64@0.25.0", "", { "os": "linux", "cpu": "arm64" }, "sha512-h=="],

    "@esbuild/linux-x64": ["@esbuild/linux-x64@0.25.0", "", { "os": "linux", "cpu": "x64" }, "sha512-i=="],

    "@w/b": ["@w/b@workspace:packages/b"],

    "esbuild": ["esbuild@0.25.0", "", { "bin": { "esbuild": "bin/esbuild" } }, "sha512-j=="],

    "gensync": ["gensync@1.0.0-beta.2", "", {}, "sha512-f=="],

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

    // As esbuild calls the one the tests run on.
    std::string machine = lol::update::kTarget == "linux-x86_64"    ? "linux-x64"
                          : lol::update::kTarget == "linux-aarch64" ? "linux-arm64"
                                                                    : "darwin-arm64";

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
        // The cache has a prerelease by a hash; which one it is, its package.json says.
        unpack(at, "gensync", "1.0.0-00ff", {{"package.json", R"({"version":"1.0.0-beta.1"})"}});
        put(unpack(at,
                   "gensync",
                   "1.0.0-4049",
                   {{"package.json", R"({"version":"1.0.0-beta.2"})"}, {"index.js", "gen\n"}}),
            modules / "gensync",
            how);
        put(unpack(at, "esbuild", "0.25.0", {{"bin/esbuild", "#!node\n"}}),
            modules / "esbuild",
            how);
        put(unpack(at, "@esbuild/" + machine, "0.25.0", {{"bin/esbuild", "program"}}),
            modules / "@esbuild" / machine,
            how);
        link(modules / ".bin/esbuild", "../@esbuild/" + machine + "/bin/esbuild");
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

// ---- Python ------------------------------------------------------------------------------------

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

constexpr std::string_view kUvLock = R"(version = 1
revision = 3
requires-python = ">=3.10"

[[package]]
name = "click"
version = "8.1.7"
source = { registry = "https://pypi.org/simple" }
dependencies = [
    { name = "colorama", marker = "sys_platform == 'win32'" },
]

[[package]]
name = "flask-login"
version = "0.6.0"
source = { registry = "https://pypi.org/simple" }

[[package]]
name = "my-proj"
version = "0.1.0"
source = { editable = "." }

[package.metadata]
requires-dist = [{ name = "click" }]
)";

struct Python : Kinds {
    using Files = std::map<std::string, std::string>;

    // `by`: what names the versions, `uv.lock` or `requirements.txt`, with `text` in it.
    Python(const std::string& by, std::string_view text) {
        write_file(root / ".gitignore", ".venv/\ndist/\n.env\n");
        write_file(root / by, std::string{text});
        git.git(root, {"add", "-A"});
        git.git(root, {"commit", "-q", "-m", "python"});
        git.git(root, {"push", "-q", "origin", "main"});
        write_file(python / "lib/python3.15/ensurepip/_bundled/pip-26.3.1-py3-none-any.whl", "zip");
        environment(root, "0.13.10");
    }

    fs::path python = dir.path() / "python"; // the interpreter's own directory

    // An empty environment, as `uv sync` begins with it: the same in each checkout, but for its
    // path and uv's version.
    void environment(const fs::path& checkout, const std::string& uv) const {
        const auto at = checkout / ".venv";
        write_file(at / "pyvenv.cfg",
                   std::format("home = {}\nuv = {}\n"
                               "include-system-site-packages = false\nprompt = shop\n",
                               (python / "bin").string(),
                               uv));
        write_file(at / ".gitignore", "*");
        write_file(at / ".lock", "");
        write_file(at / "bin/activate",
                   std::format("VIRTUAL_ENV='{}'\nPS1='(shop) '\nexport VIRTUAL_ENV\n",
                               fs::canonical(at).string()));
        fs::create_symlink(python / "bin/python3.15", at / "bin/python");
        fs::create_symlink("python", at / "bin/python3");
        fs::create_directories(checkout / kSite);
        fs::create_symlink("lib", at / "lib64");
    }

    // `source` compiled, as Python writes it: a head with the source's time and size, then `code`.
    static std::string compile(const fs::path& source, const std::string& code = "code") {
        const auto at = fs::path{"__pycache__"} / (source.stem().string() + ".cpython-315.pyc");
        struct stat st{};
        REQUIRE(::stat(source.c_str(), &st) == 0);
        std::string head{"\x57\x0e\r\n\0\0\0\0", 8};
        for (const auto n : {static_cast<std::uint32_t>(st.st_mtim.tv_sec),
                             static_cast<std::uint32_t>(st.st_size)}) {
            for (unsigned shift = 0; shift < 32; shift += 8) {
                head += static_cast<char>((n >> shift) & 0xffU);
            }
        }
        write_file(source.parent_path() / at, head + code);
        return at.generic_string();
    }

    enum class By : std::uint8_t { uv, pip };

    // The package `dist` (`click-8.1.7`), its files relative to site-packages. pip compiles them as
    // it installs them, and ends its lines as Windows does.
    static void package(const fs::path& wt, const std::string& dist, Files files, By by = By::uv) {
        const auto info = dist + ".dist-info/";
        const std::string end = by == By::pip ? "\r\n" : "\n";
        files[info + "INSTALLER"] = by == By::pip ? "pip\n" : "uv";
        std::map<std::string, std::string> lines{{info + "RECORD", ",,"}}; // sorted by the path
        for (const auto& [name, text] : files) {
            write_file(wt / kSite / name, text);
            lines[name] = std::format(",sha256={},{}", record_hash(text), text.size());
            if (by == By::pip && name.ends_with(".py")) {
                const auto at = fs::path{name}.parent_path() / compile(wt / kSite / name);
                lines[at.generic_string()] = ",,";
            }
        }
        std::string record;
        for (const auto& [name, rest] : lines) {
            record += (name.contains(',') ? '"' + name + '"' : name) + rest + end;
        }
        write_file(wt / kSite / info / "RECORD", record);
    }

    void click(const fs::path& wt, By by = By::uv) const {
        environment(wt, "0.14.0");
        package(wt,
                "click-8.1.7",
                {{"click/core.py", "ANSWER = 1\n"},
                 {"click/py.typed", ""},
                 {"a,b.txt", "ab\n"},
                 {std::string("../../../bin") + "/click", "#!python\n"}},
                by);
        compile(wt / kSite / "click/core.py"); // as the first import does
    }
};

const std::string kCore = std::string{kSite} + "click/__pycache__/core.cpython-315.pyc";
const std::string kRecord = std::string{kSite} + "click-8.1.7.dist-info/RECORD";

// What somebody does in a worktree, below `rel`.
Python::Make noted(const std::string& rel) {
    return [rel](const fs::path& wt) { write_file(wt / rel, "mine\n"); };
}

Python::Make added(const std::string& rel, const std::string& text) {
    return [rel, text](const fs::path& wt) {
        std::ofstream(wt / rel, std::ios::app | std::ios::binary) << text;
    };
}

// Nobody writes into the pipe: to open it as a file waits for ever.
Python::Make piped(const std::string& rel) {
    return [rel](const fs::path& wt) {
        fs::remove(wt / rel);
        REQUIRE(::mkfifo((wt / rel).c_str(), 0600) == 0);
    };
}

Python::Make installed(const std::string& dist, const Python::Files& files) {
    return [dist, files](const fs::path& wt) { Python::package(wt, dist, files); };
}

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
    // The cache has several versions, and so has the lock: this place is one's.
    const auto other = [&](const std::string& version, const std::string& place) {
        return [&t, version, place](const fs::path& wt) {
            fs::copy(t.cache(wt) / ("left-pad@" + version + "@@@1/index.js"),
                     wt / place / "index.js",
                     fs::copy_options::overwrite_existing);
        };
    };
    t.stays("older", copied, other("1.1.0", "node_modules/left-pad"), pad);
    t.stays("newer", copied, other("1.3.0", "node_modules/lp"), "node_modules/lp/index.js");
    t.stays(
        "prerelease",
        linked,
        [&](const fs::path& wt) {
            write_file(wt / "node_modules/gensync/package.json", R"({"version":"1.0.0-beta.1"})");
        },
        "node_modules/gensync/"); // the cache's own says so, too: nothing there is the locked one
    const auto redirected = [](const std::string& rel, const std::string& to) {
        return [rel, to](const fs::path& wt) {
            fs::remove_all(wt / rel);
            Bun::link(wt / rel, to);
        };
    };
    // To a file or a package that is there, and that the lock names.
    t.stays("command",
            linked,
            redirected("node_modules/.bin/parser", "../@w/b/cli.js"),
            "node_modules/.bin/parser");
    t.stays("program",
            linked,
            redirected("node_modules/.bin/esbuild", "../esbuild/bin/esbuild"),
            "node_modules/.bin/esbuild");
    t.stays("package", linked, redirected("node_modules/left-pad", "lp"), "node_modules/left-pad");
    t.stays("workspace",
            linked,
            redirected("node_modules/@w/b", "../../packages/./b"),
            "node_modules/@w/b");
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

TEST_CASE("app: what Bun installed in its isolated layout stays, whatever its links lead to",
          "[app][worktree]") {
    Bun t;
    const Bun::Make isolated = [&](const fs::path& wt) { t.isolated(wt); };
    t.stays("isolated", isolated, [](const fs::path&) {}, "node_modules/");
    t.stays(
        "redirected",
        isolated,
        [](const fs::path& wt) {
            fs::remove(wt / "node_modules/left-pad");
            Bun::link(wt / "node_modules/left-pad", ".bun/is-odd@3.0.1/node_modules/is-odd");
        },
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

TEST_CASE("app: a virtual environment goes when the commit pins what is in it, and a hash or the "
          "main checkout vouches for each file",
          "[app][worktree]") {
    // The hash of a real RECORD's INSTALLER.
    REQUIRE(record_hash("pip\n") == "zuuue4knoyJ-UwPPXg8fezS7VCrXJQrAP7zeNuwvFQg");
    SECTION("uv") {
        Python t{"uv.lock", kUvLock};
        t.goes([&](const fs::path& wt) {
            t.click(wt);
            Python::package(wt,
                            "flask_login-0.6.0",
                            {{"flask_login/__init__.py", "login\n"},
                             {"flask_login-0.6.0.dist-info/REQUESTED", ""}});
        });
    }
    SECTION("pip, that Python brought with it") {
        Python t{"requirements.txt", "# as frozen\nClick==8.1.7 # the lines\n"};
        t.goes([&](const fs::path& wt) {
            t.click(wt, Python::By::pip);
            Python::package(wt,
                            "pip-26.3.1",
                            {{"pip/x.py", "pip\n"}, {"pip-26.3.1.dist-info/REQUESTED", ""}},
                            Python::By::pip);
        });
    }
}

TEST_CASE("app: a patched module, a note or a setting in a virtual environment stays",
          "[app][worktree]") {
    Python t{"uv.lock", kUvLock};
    const Python::Make click = [&](const fs::path& wt) { t.click(wt); };
    const auto site = std::string{kSite};
    const Python::Make samesize = [&](const fs::path& wt) {
        write_file(wt / kSite / "click/core.py", "ANSWER = 2\n");
    };
    t.stays("patched", click, samesize, site + "click/");
    t.stays("noted", click, noted(site + "click/NOTES"), site + "click/NOTES");
    const std::string pyc = "click/__pycache__/";
    t.stays("gone", click, noted(site + pyc + "gone.cpython-315.pyc"), site + pyc + "gone");
    t.stays("uncompiled", click, noted(kCore), kCore);
    t.stays("exported",
            click,
            added(".venv/bin/activate", "export TOKEN=mine\n"),
            ".venv/bin/activate");
    t.stays("setting",
            click,
            added(".venv/pyvenv.cfg", "include-system-site-packages = true\n"),
            ".venv/pyvenv.cfg");
    t.stays(
        "version",
        click,
        [](const fs::path& wt) {
            auto text = slurp(wt / ".venv/pyvenv.cfg");
            write_file(wt / ".venv/pyvenv.cfg",
                       text.replace(text.find("0.14.0"), 6, "0.14.0 ask Ann first"));
        },
        ".venv/pyvenv.cfg");
    t.stays("script", click, noted(".venv/bin/deploy"), ".venv/bin/deploy");
    // Somebody's pipe is no file.
    t.stays("pipe", click, piped(kCore), kCore);
    t.stays("pipedcfg", click, piped(".venv/pyvenv.cfg"), ".venv/");
    t.stays("pipedrecord", click, piped(kRecord), ".venv/");
    t.stays( // nor is a link, whatever it leads to
        "linked",
        click,
        [&](const fs::path& wt) {
            const auto mine = t.root.parent_path() / "mine.pyc";
            fs::rename(wt / kCore, mine);
            fs::create_symlink(mine, wt / kCore);
        },
        kCore);
    t.stays(
        "python",
        click,
        [](const fs::path& wt) {
            fs::remove(wt / ".venv/bin/python");
            fs::create_symlink("/opt/mine/bin/python3.15", wt / ".venv/bin/python");
        },
        ".venv/bin/python");

    // Nothing is read as long as a name is enough: `.venv/` comes first, and is not to blame.
    t.stays(
        "unread",
        click,
        [&](const fs::path& wt) {
            samesize(wt);
            fs::remove_all(wt / kSite / "click/__pycache__");
            write_file(wt / "dist/app.js", "built\n");
        },
        "dist/app.js");

    // The main checkout's `ask repo` is not the `ask fix` of the worktree called so, whatever a
    // path of either would say.
    write_file(t.root / ".venv/NOTES", "ask repo\n");
    t.stays(
        "fix",
        click,
        [](const fs::path& wt) { write_file(wt / ".venv/NOTES", "ask fix\n"); },
        ".venv/NOTES");
    const auto line = [](const fs::path& checkout) {
        return std::format("# see {}/.venv\n", checkout.string());
    };
    added(".venv/bin/activate", line(fs::canonical(t.root)))(t.root);
    t.stays(
        "path",
        click,
        [&](const fs::path& wt) { added(".venv/bin/activate", line(fs::canonical(wt)))(wt); },
        ".venv/bin/activate");

    fs::remove_all(t.root / ".venv");
    t.stays("alone", click, [](const fs::path&) {}, ".venv/");
}

TEST_CASE("app: what no lock file and no RECORD stands for keeps a virtual environment",
          "[app][worktree]") {
    Python t{"uv.lock", kUvLock};
    const Python::Make click = [&](const fs::path& wt) { t.click(wt); };
    const Python::Make by_pip = [&](const fs::path& wt) { t.click(wt, Python::By::pip); };
    // A line in a RECORD is somebody's when no installer writes it, whether it reads as one or not.
    const auto first = ".venv/"; // none of the package's files has a proof any more
    t.stays("words", click, added(kRecord, "remember this"), first);
    t.stays("commas", click, added(kRecord, "review before release,,\n"), first);
    t.stays("hashed", click, added(kRecord, "review,sha256=before,3\n"), first);
    t.stays(
        "quoted",
        click,
        [&](const fs::path& wt) {
            auto text = slurp(wt / kRecord);
            const std::string line = "click/py.typed,";
            write_file(wt / kRecord,
                       text.replace(text.find(line), line.size(), "\"click/py.typed\","));
        },
        first);
    t.stays("twice", by_pip, added(kRecord, "click/__pycache__/core.cpython-315.pyc,,\r\n"), first);

    // What the next install would not write again.
    t.stays("unpinned", click, installed("ipython-9.0.0", {{"ipython/x.py", "x\n"}}), first);
    t.stays("newer", click, installed("flask_login-0.6.1", {{"login.py", "x\n"}}), first);
    t.stays("folder", // built from what was in it that day
            click,
            installed("my_proj-0.1.0",
                      {{"my_proj-0.1.0.dist-info/direct_url.json",
                        R"({"url":"file:///src","dir_info":{}})"}}),
            first);

    t.stays("wheels", // the pinned version, from a folder of them: uv notes when it was built
            click,
            installed("flask_login-0.6.0",
                      {{"login.py", "mine\n"},
                       {"flask_login-0.6.0.dist-info/uv_cache.json", R"({"timestamp":{}})"}}),
            first);
}

TEST_CASE("app: requirements bring back what they pin, and only those beside the environment",
          "[app][worktree]") {
    Python t{"requirements.txt",
             "click==8.1.7\n# ipython==9.0.0\nflask-login>=0.6\n"
             "rich==15.0.0 ; sys_platform == 'win32'\n"};
    for (const auto* other : {"a", "b", "c"}) {
        write_file(t.root / other / "requirements.txt", "flask-login==0.6.0\n");
    }
    t.git.git(t.root, {"add", "-A"});
    t.git.git(t.root, {"commit", "-q", "-m", "others"});
    t.git.git(t.root, {"push", "-q", "origin", "main"});
    // Failure first: git was started once for each requirements file of the whole commit.
    const auto wt = t.worktree("counted");
    t.click(wt);
    t.land(wt);
    std::size_t read = 0;
    const RunCommand run = [&](std::span<const std::string> argv, const fs::path& cwd) {
        read += std::ranges::contains(argv, "cat-file") && std::ranges::contains(argv, "blob");
        return t.git.runner()(argv, cwd);
    };
    const auto r = prune_worktrees(t.root, {.base = "origin/main", .now = t.moved}, run);
    REQUIRE(r.has_value());
    CHECK(listed(*r, wt));
    CHECK(read == 1);

    for (const std::string dist : {"ipython-9.0.0", "flask_login-0.6.0", "rich-15.0.0"}) {
        t.stays(
            dist.substr(0, dist.find('-')),
            [&](const fs::path& in) { t.click(in); },
            [&](const fs::path& in) { Python::package(in, dist, {{"mine/x.py", "x\n"}}); },
            ".venv/");
    }
}

TEST_CASE("app: a look through a worktree that lol's end cuts short moves nothing",
          "[app][worktree]") {
    Python t{"uv.lock", kUvLock};
    const auto wt = t.worktree("half");
    t.click(wt);
    t.land(wt);
    std::stop_source ended;
    ended.request_stop();
    const auto r = t.prune({.stop = ended.get_token(), .now = t.moved});
    CHECK(t.kept_why(r, wt) == "lol ended while it looked through it");
    CHECK(t.prune({.now = t.moved}).quarantined.size() == 1);
}

TEST_CASE("app: a virtual environment whose emptying was cut short goes on the next day",
          "[app][worktree]") {
    Python t{"uv.lock", kUvLock};
    const auto wt = t.worktree("cut");
    t.click(wt);
    const auto at = t.trash(wt);
    // What goes first is gone: the sources git has, then some of the package's own files.
    fs::remove(at / "uv.lock");
    fs::remove(at / kSite / "click/core.py");
    fs::remove(at / kSite / "a,b.txt");
    const auto r = t.prune({.now = t.next_day});
    INFO(t.kept_why(r, at));
    CHECK(t.gone(r, at));
}
