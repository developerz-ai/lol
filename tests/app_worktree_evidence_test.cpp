// What a build, an install or a test run leaves in a worktree, kind by kind: it goes, and a note or
// a patched file in the middle of it stays. Each kind is laid out as the tool itself does it (tried
// with npm 11, pnpm 10, yarn 4, Cargo 1.85 and 1.100, pytest 9, mypy 1 and ruff 0.17).
#include "support/worktree_fixture.hpp"
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace lol::app;
using namespace lol::app::test;
namespace fs = std::filesystem;

namespace {

using std::chrono::system_clock;

constexpr std::string_view kTag = "Signature: 8a477f597d28d172789f06886806bc55\n"
                                  "# This file is a cache directory tag created by ";

// Does the filesystem under `dir` say when a file was made? Without it no install is proven.
bool tells_births(const fs::path& dir) {
    alignas(8) std::array<char, 256> buf{};
    std::uint32_t mask = 0;
    const auto rc = ::syscall(SYS_statx, AT_FDCWD, dir.c_str(), 0, 0x800U, buf.data());
    std::memcpy(&mask, buf.data(), sizeof mask);
    return rc == 0 && (mask & 0x800U) != 0;
}

// Until what is written next to `p` is younger than `p`: a file's time is a clock tick.
void next_tick(const fs::path& p) {
    struct stat was{};
    struct stat now{};
    REQUIRE(::lstat(p.c_str(), &was) == 0);
    const auto probe = p.parent_path() / "probe";
    do {
        write_file(probe, "x");
        REQUIRE(::lstat(probe.c_str(), &now) == 0);
        fs::remove(probe);
    } while (std::pair{now.st_ctim.tv_sec, now.st_ctim.tv_nsec} <=
             std::pair{was.st_ctim.tv_sec, was.st_ctim.tv_nsec});
}

// A repo of many languages; `make` fills a worktree with what a tool leaves there.
struct Tools : Trash {
    Tools() {
        write_file(
            root / ".gitignore",
            "build/\ntarget/\nnode_modules/\n.yarn/\n__pycache__/\n.pytest_cache/\n.mypy_cache/\n"
            ".ruff_cache/\n.env\n");
        for (const auto* lock :
             {"package-lock.json", "pnpm-lock.yaml", "yarn.lock", "Cargo.lock"}) {
            write_file(root / lock, "locked\n");
        }
        write_file(root / "pkg/a.py", "def f(): return 1\n");
        git.git(root, {"add", "-A"});
        git.git(root, {"commit", "-q", "-m", "tools"});
        git.git(root, {"push", "-q", "origin", "main"});
    }

    using Make = std::function<void(const fs::path&)>;

    // What `make` left there goes, all of it.
    void goes(const Make& make) {
        const auto wt = worktree("goes");
        make(wt);
        const auto at = trash(wt);
        const auto r = prune({.now = next_day});
        INFO(kept_why(r, at));
        CHECK(gone(r, at));
    }

    // With `change` made to it the worktree is not even moved: the file `why` (or one in there)
    // keeps it.
    void
    stays(const std::string& name, const Make& make, const Make& change, const std::string& why) {
        INFO(name);
        const auto wt = worktree(name);
        make(wt);
        change(wt);
        land(wt);
        const auto before = files(wt);
        const auto r = prune({.now = moved});
        INFO(kept_why(r, wt));
        CHECK(kept_why(r, wt).starts_with("ignored " + why));
        CHECK(files(wt) == before);
    }
};

void patch(const fs::path& file) {
    std::ofstream(file, std::ios::app) << "// patched by hand\n";
}

// ---- node_modules: files, then the installer's record
// --------------------------------------------

void npm(const fs::path& wt) {
    const fs::path at = "node_modules";
    write_file(wt / at / "left-pad/index.js", "module.exports = 1\n");
    write_file(wt / at / "@scope/lib/package.json", "{}\n");
    write_file(wt / at / "@scope/lib/main.js", "lib\n");
    write_file(wt / at / "@scope/lib/node_modules/dep/index.js", "dep\n");
    // esbuild's install links its binary out of the package for this machine: one file, two
    // packages.
    write_file(wt / at / "@esbuild/linux-x64/bin/esbuild", "binary\n");
    fs::create_directories(wt / at / "esbuild/bin");
    fs::create_hard_link(wt / at / "@esbuild/linux-x64/bin/esbuild",
                         wt / at / "esbuild/bin/esbuild");
    fs::create_directories(wt / at / ".bin");
    fs::create_symlink("../left-pad/index.js", wt / at / ".bin/left-pad");
    write_file(wt / "packages/a/node_modules/dep/index.js", "dep\n"); // a workspace's own
    next_tick(wt / "packages/a/node_modules/dep/index.js");
    write_file(wt / at / ".package-lock.json", "{}\n");
    next_tick(wt / at / ".package-lock.json");
}

// The second install writes over the record: what it adds is younger than the first.
void npm_again(const fs::path& wt) {
    std::ofstream(wt / "node_modules/.package-lock.json") << "{\"more\": 1}\n";
}

void pnpm(const fs::path& wt, const fs::path& store, const std::string& version) {
    const auto modules = wt / "node_modules";
    const auto package = modules / ".pnpm/left-pad@1.3.0/node_modules/left-pad";
    write_file(store / wt.filename() / "0a1b", "module.exports = 1\n");
    fs::create_directories(package);
    fs::create_hard_link(store / wt.filename() / "0a1b", package / "index.js");
    fs::create_directory_symlink(".pnpm/left-pad@1.3.0/node_modules/left-pad",
                                 modules / "left-pad");
    write_file(modules / ".bin/left-pad", "#!/bin/sh\n");
    next_tick(modules / ".bin/left-pad");
    write_file(modules / ".modules.yaml",
               std::format("{{\"packageManager\": \"pnpm@{}\"}}\n", version));
    write_file(modules / ".pnpm/lock.yaml", "lock\n");
    write_file(modules / ".pnpm-workspace-state-v1.json", "{}\n");
    next_tick(modules / ".pnpm-workspace-state-v1.json");
}

// ---- Cargo
// ---------------------------------------------------------------------------------------

struct Unit {
    system_clock::time_point began = system_clock::now() - std::chrono::minutes{10};
    system_clock::time_point ended = began + std::chrono::seconds{20};
    system_clock::time_point within = began + std::chrono::seconds{10};

    // A file the unit made.
    void write(const fs::path& p, const std::string& text = "made\n") const {
        write_file(p, text);
        write_time(p, within);
    }

    void fingerprint(const fs::path& dir, const std::string& name, const fs::path& invoked) const {
        write_file(invoked / "invoked.timestamp", "x");
        write_time(invoked / "invoked.timestamp", began);
        write_file(dir / name, "0123456789abcdef");
        write_file(dir / (name + ".json"), "{}");
        write_time(dir / name, ended);
        write_time(dir / (name + ".json"), ended);
    }
};

void cargo_top(const fs::path& target) {
    write_file(target / "CACHEDIR.TAG", std::string{kTag} + "cargo.\n");
    write_file(target / ".rustc_info.json", "{}");
    write_file(target / "debug/.cargo-lock", "");
    write_file(target / "debug/app.d",
               "/somewhere/else/target/debug/app: /somewhere/else/src/main.rs\n");
    const auto state = target / "debug/incremental/app-0bf83iapfteml";
    write_file(state / "s-hpc34kmlgr-0cph7dm.lock", "");
    write_file(state / "s-hpc34kmlgr-0cph7dm-4dvbd0gazy1/dep-graph.bin", "x");
    write_file(state / "s-hpc34kmlgr-0cph7dm-4dvbd0gazy1/0a1b2c3d4e5f6g7h8i9j0k1l2.o", "x");
}

// As Cargo 1.85 lays it out.
void cargo(const fs::path& wt) {
    const auto debug = wt / "target/debug";
    const Unit unit;
    cargo_top(wt / "target");
    unit.fingerprint(debug / ".fingerprint/app-1806d173e911a2dc",
                     "bin-app",
                     debug / ".fingerprint/app-1806d173e911a2dc");
    unit.write(debug / "deps/app-1806d173e911a2dc");
    unit.write(debug / "deps/app-1806d173e911a2dc.d");
    fs::create_hard_link(debug / "deps/app-1806d173e911a2dc", debug / "app");
    // A library for others has no hash in its name.
    unit.fingerprint(debug / ".fingerprint/app-b11972896c2a36c2",
                     "lib-app",
                     debug / ".fingerprint/app-b11972896c2a36c2");
    unit.write(debug / "deps/libapp.so");
    fs::create_hard_link(debug / "deps/libapp.so", debug / "libapp.so");
    // A build script, and what it wrote as it ran.
    unit.fingerprint(debug / ".fingerprint/app-4d3473a90a073322",
                     "run-build-script-build-script-build",
                     debug / "build/app-4d3473a90a073322");
    unit.write(debug / "build/app-4d3473a90a073322/output");
    unit.write(debug / "build/app-4d3473a90a073322/out/gen/tables.rs");
}

// As Cargo 1.100 does.
void cargo_new(const fs::path& wt) {
    const auto debug = wt / "target/debug";
    const Unit unit;
    cargo_top(wt / "target");
    const auto bin = debug / "build/app/629ab206edd0f537";
    unit.fingerprint(bin / "fingerprint", "bin-app", bin / "fingerprint");
    unit.write(bin / "fingerprint/dep-bin-app");
    unit.write(bin / "out/app");
    unit.write(bin / "out/app.d");
    fs::create_hard_link(bin / "out/app", debug / "app");
    const auto run = debug / "build/app/3357943e6125c1f6";
    unit.fingerprint(run / "fingerprint", "run-build-script-build-script-build", run / "run");
    unit.write(run / "run/stdout");
    unit.write(run / "out/gen.rs");
}

// ---- Python
// --------------------------------------------------------------------------------------

void python(const fs::path& wt) {
    write_file(wt / "pkg/__pycache__/a.cpython-315.pyc", "compiled");
    write_file(wt / ".pytest_cache/CACHEDIR.TAG", std::string{kTag} + "pytest.\n");
    write_file(wt / ".pytest_cache/README.md", "pytest's\n");
    write_file(wt / ".pytest_cache/v/cache/nodeids", "[]");
    write_file(wt / ".mypy_cache/CACHEDIR.TAG", std::string{kTag} + "mypy.\n");
    write_file(wt / ".mypy_cache/3.15/cache.0.db", "x");
    write_file(wt / ".mypy_cache/3.12/pkg/a.data.json", "{}");
    write_file(wt / ".ruff_cache/CACHEDIR.TAG", "Signature: 8a477f597d28d172789f06886806bc55");
    write_file(wt / ".ruff_cache/.gitignore", "# Automatically created by ruff.\n*\n");
    write_file(wt / ".ruff_cache/0.17.8/2169196304363676161", "x");
}

} // namespace

TEST_CASE("app: an output is made again only as its own command left it, whatever was built since",
          "[app][worktree]") {
    Tools t;
    const Tools::Make build = [](const fs::path& wt) {
        cmake_tree(wt / "build", {"app.db", "a.o"});
    };
    t.stays(
        "filled", // by the program, before another build of something else
        build,
        [](const fs::path& wt) {
            const auto dir = wt / "build";
            next_tick(dir / "app.db");
            patch(dir / "app.db");
            next_tick(dir / "app.db");
            write_file(dir / "b.o", "built");
            std::ofstream(dir / ".ninja_log", std::ios::app) << ninja_line(dir, "b.o");
        },
        "build/app.db");
    t.stays(
        "restat", // its log may name the write itself: then the command's time is no room for it
        [](const fs::path& wt) {
            cmake_tree(wt / "build", {"app.db"});
            write_file(wt / "build/build.ninja", "rule seed\n  restat = 1\n");
        },
        [](const fs::path&) {},
        "build/app.db");
    t.stays(
        "unsaid", // a Ninja before 1.11 does not say when
        build,
        [](const fs::path& wt) {
            write_file(wt / "build/.ninja_log",
                       "# ninja log v5\n10\t20\t0\tapp.db\t1a\n10\t20\t0\ta.o\t1a\n");
        },
        "build/a");
    t.stays(
        "byhand", // a build.ninja proves nothing alone, nor that it is generated
        [](const fs::path& wt) { write_file(wt / "build/build.ninja", "rule cc\n"); },
        [](const fs::path&) {},
        "build/build.ninja");
    t.stays(
        "byhand2",
        [](const fs::path& wt) {
            cmake_tree(wt / "build", {"a.o"});
            fs::remove(wt / "build/CMakeCache.txt");
        },
        [](const fs::path&) {},
        "build/build.ninja");
    t.goes(build);
}

TEST_CASE("app: an installed node_modules goes, a patched package or a note in it stays",
          "[app][worktree]") {
    Tools t;
    if (!tells_births(t.root)) {
        SKIP("this filesystem does not say when a file was made");
    }
    const Tools::Make install = [](const fs::path& wt) { npm(wt); };
    const std::string pad = "node_modules/left-pad/index.js";
    t.stays("patched", install, [&](const fs::path& wt) { patch(wt / pad); }, pad);
    // Older than the record the second install wrote: only the first install's time tells.
    t.stays(
        "between",
        install,
        [&](const fs::path& wt) {
            patch(wt / pad);
            next_tick(wt / pad);
            npm_again(wt);
        },
        pad);
    t.stays(
        "replaced", // by a file with an old time
        install,
        [&](const fs::path& wt) {
            write_file(wt / "mine.js", "mine\n");
            write_time(wt / "mine.js", system_clock::now() - std::chrono::hours{99});
            fs::rename(wt / "mine.js", wt / pad);
        },
        pad);
    // Patched while the clock was set back, to before node_modules was made.
    t.stays(
        "setback",
        [&](const fs::path& wt) {
            write_file(wt / "early/index.js", "patched\n");
            next_tick(wt / "early/index.js");
            fs::create_directories(wt / "node_modules");
            fs::rename(wt / "early", wt / "node_modules/left-pad");
            next_tick(wt / "node_modules/left-pad");
            write_file(wt / "node_modules/.package-lock.json", "{}\n");
        },
        [](const fs::path&) {},
        pad);
    t.stays(
        "noted",
        install,
        [](const fs::path& wt) { write_file(wt / "node_modules/left-pad/NOTES", "mine\n"); },
        "node_modules/left-pad/"); // the package stays whole, whichever file is asked first
    t.stays(
        "beside", // older than the record, and in no package
        [](const fs::path& wt) {
            write_file(wt / "node_modules/NOTES", "mine\n");
            npm(wt);
        },
        [](const fs::path&) {},
        "node_modules/NOTES");
    t.stays(
        "cached",
        install,
        [](const fs::path& wt) { write_file(wt / "node_modules/.cache/x/y.json", "{}"); },
        "node_modules/.cache/x/y.json");
    t.stays(
        "norecord", // Bun, and yarn 1, whose record tells of the last install only
        install,
        [](const fs::path& wt) {
            fs::rename(wt / "node_modules/.package-lock.json", wt / "node_modules/.yarn-integrity");
        },
        "node_modules/.yarn-integrity");
    t.goes([&](const fs::path& wt) {
        npm(wt);
        npm_again(wt);
        const std::string sha1(40, 'a');
        write_file(wt / "node_modules/.vite/vitest/CACHEDIR.TAG", std::string{kTag} + "Vitest.\n");
        write_file(wt / "node_modules/.vite/vitest" / sha1 / "results.json", R"({"version":1})");
    });
}

TEST_CASE("app: what pnpm links out of its store goes, the store stays as it is",
          "[app][worktree]") {
    Tools t;
    if (!tells_births(t.root)) {
        SKIP("this filesystem does not say when a file was made");
    }
    const auto store = t.dir.path() / "store";
    const Tools::Make install = [&](const fs::path& wt) { pnpm(wt, store, "10.34.10"); };
    const std::string index = "node_modules/.pnpm/left-pad@1.3.0/node_modules/left-pad/index.js";
    t.stays("patched", install, [&](const fs::path& wt) { patch(wt / index); }, index);
    t.stays(
        "older", // its record is a new file after every install
        [&](const fs::path& wt) { pnpm(wt, store, "9.15.0"); },
        [](const fs::path&) {},
        "node_modules/");
    t.goes([&](const fs::path& wt) {
        install(wt);
        // Another checkout links to the same file: its ctime moves, its bytes do not.
        fs::create_hard_link(wt / index, store / "another");
    });
    CHECK(slurp(store / "goes/0a1b") == "module.exports = 1\n");
}

TEST_CASE("app: what Cargo made goes, a note or a patched file in target/ stays",
          "[app][worktree]") {
    Tools t;
    const auto later = system_clock::now() - std::chrono::minutes{1};
    const auto noted = [later](const std::string& rel) {
        return [rel, later](const fs::path& wt) {
            write_file(wt / rel, "mine\n");
            write_time(wt / rel, later);
        };
    };
    const std::string out = "target/debug/build/app-4d3473a90a073322/out/";
    const std::string unit = "target/debug/build/app/3357943e6125c1f6/out/";
    t.stays("top", cargo, noted("target/notes.txt"), "target/notes.txt");
    t.stays("profile", cargo, noted("target/debug/app.db"), "target/debug/app.db");
    t.stays("deps", cargo, noted("target/debug/deps/notes.txt"), "target/debug/deps/notes.txt");
    t.stays("patched", cargo, noted(out + "gen/tables.rs"), out + "gen/tables.rs");
    t.stays("patched2", cargo_new, noted(unit + "gen.rs"), unit + "gen.rs");
    t.stays("noted2", cargo_new, noted(unit + "notes.txt"), unit + "notes.txt");
    t.stays(
        "binary", // replaced by one of the user's
        cargo,
        [&](const fs::path& wt) {
            fs::remove(wt / "target/debug/app");
            noted("target/debug/app")(wt);
        },
        "target/debug/app");
    t.stays(
        "untagged", // a directory that is only called target
        cargo,
        [](const fs::path& wt) { write_file(wt / "target/CACHEDIR.TAG", "mine\n"); },
        "target/");
    t.goes(cargo);
}

TEST_CASE("app: both of Cargo's layouts go, also after an emptying that was cut short in them",
          "[app][worktree]") {
    Tools t;
    for (const auto& [name, make] :
         std::vector<std::pair<std::string, Tools::Make>>{{"old", cargo}, {"new", cargo_new}}) {
        INFO(name);
        const auto wt = t.worktree(name);
        make(wt);
        const auto at = t.trash(wt);
        // What goes first is gone: the binaries, then some units.
        fs::remove(at / "target/debug/app");
        fs::remove(at / "target/debug/libapp.so");
        fs::remove_all(at / "target/debug/deps");
        fs::remove_all(at / "target/debug/.fingerprint/app-1806d173e911a2dc");
        fs::remove_all(at / "target/debug/build/app/3357943e6125c1f6/out");
        const auto r = t.prune({.now = t.next_day});
        INFO(t.kept_why(r, at));
        CHECK(t.gone(r, at));
    }
}

TEST_CASE("app: what Python's tools compile and cache goes, what they do not name stays",
          "[app][worktree]") {
    Tools t;
    const auto noted = [](const std::string& rel) {
        return [rel](const fs::path& wt) { write_file(wt / rel, "mine\n"); };
    };
    // Its source is in no commit: the compiled file may be all there is.
    t.stays("orphan",
            python,
            noted("pkg/__pycache__/gone.cpython-315.pyc"),
            "pkg/__pycache__/gone.cpython-315.pyc");
    t.stays("pynote", python, noted("pkg/__pycache__/notes.txt"), "pkg/__pycache__/notes.txt");
    t.stays("pytest", python, noted(".pytest_cache/v/notes"), ".pytest_cache/v/notes");
    t.stays("mypy", python, noted(".mypy_cache/3.15/notes.db"), ".mypy_cache/3.15/notes.db");
    t.stays("ruff", python, noted(".ruff_cache/0.17.8/notes"), ".ruff_cache/0.17.8/notes");
    t.stays(
        "tag",
        python,
        [](const fs::path& wt) { write_file(wt / ".ruff_cache/.gitignore", "*\n"); },
        ".ruff_cache/.gitignore");
    t.goes(python);
}

TEST_CASE("app: a package patched in the trash stays there whole, the others go",
          "[app][worktree]") {
    Tools t;
    if (!tells_births(t.root)) {
        SKIP("this filesystem does not say when a file was made");
    }
    const auto wt = t.worktree("done");
    npm(wt);
    const auto at = t.trash(wt);
    patch(at / "node_modules/@scope/lib/package.json");
    write_time(at / "node_modules/@scope/lib/package.json", t.after);
    const auto r = t.prune({.now = t.next_day});
    CHECK(Trash::files(at) == std::set<std::string>{"node_modules/@scope/lib/package.json",
                                                    "node_modules/@scope/lib/main.js"});
    CHECK(t.kept_why(r, at).starts_with("2 left in it: "));
}
