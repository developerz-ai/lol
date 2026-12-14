# lol — C++23 tech stack and build decision record (draft)

Date: 2026-12-14. Versions were checked against GitHub releases and the vcpkg registry on that date (`gh api`, vcpkg `versions/baseline.json`).
"vcpkg" means the version the pinned baseline `773a86e4` (vcpkg master, 2026-12-14) resolves to. That is the version we actually build.
Compiler feature support was **probed locally** by compiling small test programs (section 5).

## 0. Local machine (this dev box, Ubuntu 24.04.5)

| Tool | Installed | Notes |
|---|---|---|
| g++ | **16.0.1** (trunk 20260315, PPA), also g++-13 | gcc-14/15 not installed. g++-16 passes every C++23 probe |
| clang++ | **22.1.8** (default), also clang++-18 | clang-18 + libstdc++-16 fails even `<expected>` (old clang concepts bug). Use clang-22 |
| libc++ | only **18** (`/usr/lib/llvm-18`) | no `<generator>` and no `<flat_map>`. Install `libc++-22-dev` if you want to test the macOS-like stdlib |
| clang-format / clang-tidy | 22.1.8 | both configs below validate (`clang-tidy --verify-config` OK) |
| cmake | **3.28.3** | enough for presets v6. Upstream is 4.5.1. 3.29+ adds `CMAKE_LINKER_TYPE`, 3.30+ adds `import std`. Consider adding a cmake 4.x module to the `pc` repo |
| ninja | 1.11.1 | upstream 1.13.2 |
| ccache | 4.9.1 | upstream 4.14.4 |
| mold | 2.30.0 | upstream 3.0.0 |
| ripgrep | 14.1.0 | |
| sqlite3 | CLI 3.53.4; dev headers 3.45.1 | headers are not used (vcpkg provides 3.53.4) |
| OpenSSL | 3.0.13 (headers present, `libssl.a` from libssl-dev) | not used for dist builds (vcpkg provides 3.5.10 LTS) |
| libcurl | 8.5.0 .pc file, **no headers** | irrelevant, curl is not picked |
| Boost | **not installed** (`/usr/include/boost` missing) | fine, vcpkg provides it |
| vcpkg | **not installed**, `VCPKG_ROOT` unset | needed. Clone to `~/vcpkg` and export `VCPKG_ROOT` (good candidate for a `pc` module) |
| zig | not installed | not needed by the recommended path |
| docker | present | used to run the Alpine/musl dist build locally: `docker run -v $PWD:/src -w /src -e LOL_VERSION=0.0.0 alpine:3.23 sh ci/build-musl.sh` |

## 1. Dependency fetching: **vcpkg manifest mode**, pinned baseline, plus one overlay port

Use vcpkg manifest mode for everything (`vcpkg.json` + `builtin-baseline`). isocline is not in the registry, so it is an overlay port. No third-party source is tracked in git.

Why vcpkg and not CPM or FetchContent:
- **OpenSSL is the deciding factor.** We need a static OpenSSL on musl x86_64/aarch64 and on macOS arm64. vcpkg builds it with one line. With CPM or FetchContent we would have to maintain an OpenSSL build ourselves, because it has no CMake build.
- **Static by default.** The default triplets (`x64-linux`, `arm64-linux`, `arm64-osx`) already link everything statically, which is what the release build wants.
- **Binary caching.** The cache is a `files,<dir>` source plus `actions/cache`. Cold CI builds of Boost and OpenSSL take about 10 minutes. Warm builds restore in seconds.
- **Granular Boost ports.** We pull only `boost-asio[ssl]`, beast, json, process, regex, container, describe and url, not all of Boost.
- **Reproducible.** One baseline SHA pins every version.

Trade-off: vcpkg ships **Boost 1.92.0**. Boost 1.93.0 was released on 2026-12-11 and has not landed in vcpkg yet, so take it with a baseline bump when it does. 1.92 has everything we need.

How the other options compare:
- **CPM.cmake v0.43.2** is great for header-only libraries, and Boost even publishes `boost-1.93.0-cmake.tar.xz` for it. It cannot handle OpenSSL cleanly.
- **FetchContent** has the same OpenSSL problem and no binary cache.
- **System packages** cannot give us static, version-pinned dependencies across distros or macOS.

Overlay port: `vcpkg-ports/isocline` (registered in `vcpkg-configuration.json`), `vcpkg_from_github` pinned to commit `8d6dc1ef` (2026-04-23) and its archive's SHA512; the port's own CMakeLists builds `src/isocline.c` (a single TU that `#include`s the rest) and exports `isocline::isocline`.

## 2. Picks (one per need)

| Need | Pick | Version (vcpkg / upstream latest) | License | Why / notes |
|---|---|---|---|---|
| HTTP + TLS + streaming | **Boost.Beast + Boost.Asio (`[ssl]`) + OpenSSL** | Boost 1.92.0 / 1.93.0; OpenSSL **3.5.10 LTS** (supported to 2030; 4.1.1 exists upstream) | BSL-1.0; Apache-2.0 | Native `co_await` integration with our concurrency model. Gives byte-level control for SSE: `http::response_parser<buffer_body>` + `async_read_some`. Cancellation via `cancellation_slot`. 1.93 adds "operations honor cancellation between intermediate ops" and Asio is up to 25% faster. **Costs we own:** (a) redirect following (GitHub asset downloads 302 to `objects.githubusercontent.com`); (b) `HTTPS_PROXY`/`NO_PROXY` via CONNECT tunnel, about 150 LOC; (c) CA bundle discovery (section 8); (d) no HTTP/2, which LLM APIs do not need. libcurl 8.24 would give us proxy, redirect and HTTP/2 for free, but integrating its multi-socket API with Asio is ugly. cpr (1.15.1) is blocking and callback-based, a bad fit for coroutines. |
| URL parsing | **Boost.URL** | 1.92 | BSL-1.0 | base_url config, proxy URLs, redirects |
| JSON | **Boost.JSON** | 1.92 | BSL-1.0 | A DOM is mandatory: tool-call arguments and JSON-schema tool definitions are arbitrary JSON. Has `value_to/value_from` + Boost.Describe for typed request/response structs. `stream_parser` for incremental parsing. Same family as Beast, so string_view and allocator interop. 1.93 deprecates `is_*` trait customization in favor of `use_category`, so write new code that way. Alternative: glaze 9.1.0 (MIT) is faster with reflection but weaker for untyped DOM-heavy code. Not worth a second JSON library. |
| SQLite | **SQLiteCpp** (`[sqlite]` feature → vcpkg sqlite3 **3.53.4**) | vcpkg 3.3.3 / upstream 3.4.0 | MIT | Thin RAII wrapper: `Database`, `Statement`, `Transaction`, exceptions. Sessions DB `~/.lol/lol.db` with `PRAGMA journal_mode=WAL; synchronous=NORMAL; busy_timeout=5000; foreign_keys=ON`. Migrations via `PRAGMA user_version`. sqlite_orm (1.9.1, last release 2025-02) is too magic and too slow to compile. |
| CLI args | **CLI11** | 2.7.2 | BSD-3 | Subcommands (`lol update`, `lol sessions ls`), env-var binding (`->envname("LOL_MODEL")`), config-file support, good help output. |
| REPL / line editing | **isocline** (vcpkg overlay port) | v1.1.0 / HEAD `8d6dc1ef` 2026-04 | MIT | Pure C, no deps. Has history file, tab completion (slash commands, paths), hints, multi-line input, syntax highlighting, bbcode-style color markup, Unicode wide chars, and works on Linux and macOS. replxx (vcpkg 0.0.4, last master commit **2021-11**) is effectively dormant. linenoise-ng is **archived**. |
| Terminal output / color | **fmt 12.2.1** (`fmt::print`, `fmt::styled`, `fg(color)`) | 12.2.1 | MIT | One formatter for everything, also used by spdlog (external fmt). `std::print` works too (section 5), but fmt has the color API and identical behavior on every stdlib. Detect TTY with `isatty` + `NO_COLOR`/`CLICOLOR_FORCE`. |
| Markdown rendering | **md4c** → custom ANSI renderer | 0.6.0 | MIT | SAX-style C parser with callbacks for enter/leave block/span. Emit ANSI: bold, italic, code spans dim or inverse, fenced code with a gutter, lists, headings. For streaming, render completed blocks as they close and print the in-progress paragraph raw, then repaint. **FTXUI 7.0.3 rejected**: it is a full-screen TUI framework and conflicts with a line-based REPL plus scrollback. |
| Subprocess (bash tool) | **Boost.Process v2** (`boost::process::v2`) | 1.92 | BSL-1.0 | `process` + `asio::readable_pipe` for stdout/stderr → `co_await async_read_some`. Timeout = `steady_timer` raced with `async_wait` via `awaitable_operators` `\|\|`, then SIGTERM, then SIGKILL after a grace period. Run in its own process group (`setpgid` via `process_start_dir`/custom launcher init) so the whole tree is killed. Cap output size. reproc (14.2.8, MIT) is solid but blocking/poll-based, so it would need a thread per process. |
| TOML config | **toml++** | 3.5.1 | MIT | Header-only, C++17+, good error messages with source positions. Config at `~/.lol/config.toml` + project `.lol/config.toml`. JSON config reuses Boost.JSON. |
| Grep / glob tools | **Shell out to `rg --json`** when on PATH; fallback **Boost.Regex** + `std::filesystem` walk + own `**` glob matcher (about 100 LOC on `fnmatch(FNM_PATHNAME)` per segment) | ripgrep (user's), Boost 1.92 | BSL-1.0 | rg is faster than anything we would write and honors .gitignore. Boost.Regex throws `error_complexity` on catastrophic patterns, which guards against regexes the model emits, and adds no new dependency. **RE2 rejected**: it would pull in Abseil, a heavy build for a fallback path. |
| Logging | **spdlog** (external fmt) | 1.17.0 | MIT | Async rotating file sink `~/.lol/logs/lol.log`. **Never log to stdout/stderr in REPL mode.** `LOL_LOG=debug`. |
| Allocator (Linux dist) | **mimalloc** (static) | 3.5.3 | MIT | musl's malloc is slow under multithreaded JSON and string churn. Link `mimalloc-static` first. |
| Testing | **Catch2 v3** | vcpkg 3.16.1 | BSL-1.0 | `catch_discover_tests` gives per-test CTest entries, matchers, generators, built-in benchmarks, JUnit reporter for CI. doctest 2.5.3 compiles faster but has a thinner feature set. Integration tests replay recorded SSE fixtures through a local Beast server on `127.0.0.1:0`. |
| Format / lint | clang-format + clang-tidy (22 locally) | — | Apache-2.0 | Configs in section 9. Run clang-tidy via `run-clang-tidy -p build/debug` in CI, not on every compile. |

Not needed: cpr, curl, glaze, nlohmann/json (3.12.0 is fine but redundant next to Boost.JSON), FTXUI, RE2, reproc, replxx.

## 3. Concurrency model: Boost.Asio C++20 coroutines

- **One `io_context` per process** runs on a small pool (`N = min(4, hw)`) of threads. All network I/O, subprocess pipes, timers and signals are `awaitable<T>` coroutines started with `co_spawn`.
- **Each agent (main or subagent) is a coroutine tree** bound to its own `strand`. Agent state needs no locks because it is only touched on its strand. Parallel subagents use `asio::experimental::make_parallel_group(...).async_wait(wait_for_all(), use_awaitable)`, or `co_spawn` N agents and collect the results through an `experimental::concurrent_channel`.
- **Cancellation is first-class.** Ctrl-C goes to an `asio::signal_set`, which emits on a per-turn `cancellation_signal`, which is bound into every op through `bind_cancellation_slot`. SSE read, subprocess wait and subagents all unwind with `operation_aborted`. Timeouts: `co_await (op() || timer.async_wait(use_awaitable))` (awaitable operators).
- **Blocking work goes to a separate `asio::thread_pool`**: SQLite writes (a single writer, serialized by a strand), large file reads, the Boost.Regex fallback search, and md4c rendering of big outputs. Return results with `co_await asio::post(pool, use_awaitable)`-style hops or `async_compose`.
- **REPL thread.** `ic_readline()` blocks on the **main thread**. While a turn runs, the main thread waits on a `std::future`/channel. The io threads own stdout for streaming, behind a mutex-guarded "terminal writer". Do not call readline while a turn is streaming. Ctrl-C during readline is handled by isocline; during streaming it is handled by signal_set.
- **Error handling.** Use `std::expected<T, lol::Error>` on API boundaries (`as_tuple(use_awaitable)` → convert ec → expected). Exceptions stay only inside Boost internals and at the top-level `co_spawn` completion handler, which logs and reports.
- Not chosen: Boost.Cobalt (single-threaded by design, a second coroutine vocabulary) and `std::execution` (C++26, not shipping in the stdlibs we target).
- Compile-time hygiene: define `BOOST_ASIO_SEPARATE_COMPILATION` + `BOOST_BEAST_SEPARATE_COMPILATION`, and include `<boost/asio/impl/src.hpp>`, `<boost/asio/ssl/impl/src.hpp>`, `<boost/beast/src.hpp>` in **one** TU (`src/boost_impl.cpp`). Add PCH for asio/beast/json. Debug builds of Beast-heavy TUs are otherwise 10s or more each.

## 4. Static linking / distribution strategy

**Linux: fully static musl binaries built inside Alpine** (`alpine:3.23`, GCC 15.2) on native x86_64 and arm64 GitHub runners.
- The binary runs on any distro (glibc or musl, NixOS included) with no glibc version floor.
- Why not static glibc: `getaddrinfo` (which Asio's resolver uses) and `getpwuid` go through NSS and `dlopen` shared libs at runtime. Static glibc warns, and the result breaks across distros. **Fallback** if musl causes trouble: build on an old-glibc image (e.g. manylinux_2_28 or Debian 11) with `-static-libstdc++ -static-libgcc`, vcpkg static deps, and only glibc dynamic. That runs on glibc ≥ 2.28.
- musl caveats, mitigated: slow malloc (fixed by mimalloc); DNS resolver ignores NSS but reads `/etc/resolv.conf` + `/etc/hosts`, with TCP fallback since musl 1.2.4; locale is C.UTF-8 only, which is fine. vcpkg on Alpine and arm64 needs `VCPKG_FORCE_SYSTEM_BINARIES=1`.
- zig cc: rejected. It adds a toolchain we do not otherwise need, vcpkg integration is awkward, and its bundled libc++ lags.

**macOS arm64:** AppleClang (Xcode 27 on the `macos-26` runner, clang 21) with `arm64-osx` triplet static deps, linked against the OS libc++ and libSystem dynamically (the only option, and they are always present). `CMAKE_OSX_DEPLOYMENT_TARGET=14.0`. Ad-hoc `codesign -s -` (arm64 requires a signature, and the linker adds one, but re-sign after `strip`). Notarization is unnecessary for a CLI fetched by curl or by `lol update`, because quarantine xattrs are only added by browsers and other LSQuarantine-aware apps. Use Homebrew LLVM only for dev, never for dist (it would add a dylib dependency on brew's libc++).

Release flags: `-O2`, LTO (`CMAKE_INTERPROCEDURAL_OPTIMIZATION`), `-ffunction-sections -fdata-sections -Wl,--gc-sections`, `strip`. Expect a binary of roughly 8 to 15 MB (OpenSSL is the bulk of it).

## 5. C++23 feature matrix (local probe results + known vendor status)

Probe: compile `#include <X>` + trivial use with `-std=c++23`.

| Feature | g++-13 | **g++-16** | clang-18 (+libstdc++16) | **clang-22 + libstdc++16** | clang-22 + **libc++ 18** | GCC 14 / 15 (known) | AppleClang 21 / libc++ (Xcode 27, known) | Use in lol? |
|---|---|---|---|---|---|---|---|---|
| `std::expected` | OK | OK | **NO** (clang<19 bug) | OK | OK | 14 ✔ / 15 ✔ | ✔ | **Yes**, core error type |
| `std::print/println` | NO | OK | NO | OK | OK | 14 ✔ | ✔ (needs deployment target ≥13.3 for float `to_chars`; we use 14.0) | Optional (fmt preferred for color) |
| `std::ranges::to`, zip/enumerate/chunk/slide | NO | OK | NO | OK | OK | 14 ✔ | ✔ | **Yes** |
| deducing `this` | NO | OK | OK | OK | OK | 14 ✔ | ✔ (Clang ≥18; AppleClang 16+) | Yes (CRTP-free mixins, recursive lambdas) |
| `std::generator` | NO | OK | NO | OK | **NO** | 14 ✔ | **✘ (libc++ has not shipped it, as of my knowledge)** | **No**: breaks macOS. Use Asio coroutines or ranges |
| `std::flat_map` | NO | OK | NO | OK | **NO** (libc++ ≥20 has it) | 14 ✘ / **15 ✔** | likely ✔ (libc++ 20+), unverified | **No** for now. Use `boost::container::flat_map` |
| `std::stacktrace` | OK* | OK | NO | OK | NO | needs `-lstdc++exp` (GCC 14+) | ✘ | No. Crash handler via `backtrace()` or Boost.Stacktrace if wanted |
| `import std` | — | — | — | — | — | GCC 15 ✔ (CMake ≥3.30) | experimental | No (tooling and ccache/clang-tidy friction) |
| `std::mdspan`, `std::move_only_function` | | | | | | 14 ✔ | `move_only_function` ✘ in libc++ (as of my knowledge) | Avoid `move_only_function`. Use `std::function` or a small own type |

**Minimum compilers:** GCC ≥ 14 and Clang ≥ 19 (with libstdc++) on Linux; AppleClang ≥ 16 (Xcode 16+) on macOS, with CI on Xcode 27. The release toolchain is Alpine GCC 15. Rule of thumb: **only use library features that libc++ (macOS) has.** Run CI with `clang + libc++` on Linux too, so a libstdc++-only feature fails early.

## 6. Dev tooling: sanitizers, ccache, mold

- Presets: `debug` (mold, Catch2), `release` (LTO), `asan` (ASan + UBSan, RelWithDebInfo), `tsan` (subagent and strand races), `dist-linux`, `dist-macos`. Also a `ci` workflow preset: `cmake --workflow --preset ci`.
- Deps from vcpkg are **not** sanitizer-instrumented. That is fine for ASan/UBSan. For TSan, false positives inside OpenSSL are possible, so add a `tsan.supp` if they appear.
- Debug hardening: `_GLIBCXX_ASSERTIONS`, `_LIBCPP_HARDENING_MODE_DEBUG`, `-fno-omit-frame-pointer`.
- ccache through `CMAKE_<LANG>_COMPILER_LAUNCHER` in presets. CI caches `~/.cache/ccache` in addition to the vcpkg archives.
- mold via `-fuse-ld=mold` (works with CMake 3.28; switch to `CMAKE_LINKER_TYPE=MOLD` once on ≥3.29). macOS uses Apple's ld-prime, which is already fast.
- Per the user's global rule, wrap full suites: `heavy cmake --workflow --preset ci`.
- `compile_commands.json` is exported, so add `ln -s build/debug/compile_commands.json .` for clangd.
- Fuzzing (later): libFuzzer target for the SSE parser and the tool-call JSON → `-fsanitize=fuzzer,address`.

## 7. Self-update (`lol update`)

1. `GET https://api.github.com/repos/<owner>/lol/releases/latest` (Beast, with `User-Agent: lol/<ver>` and optional `GITHUB_TOKEN`). Compare semver with the baked-in `lol::kVersion`. Cache the check result in SQLite (`kv` table), so the passive check runs at most once a day. Opt out with `LOL_NO_UPDATE_CHECK=1` / `[update] check = false`.
2. Pick the asset `lol-<ver>-<os>-<arch>.tar.gz`. Download it plus `SHA256SUMS` + `SHA256SUMS.sig`, **following 302 redirects** (assets live on `objects.githubusercontent.com`).
3. **Verify the signature first.** `SHA256SUMS.sig` is an Ed25519 signature checked with OpenSSL `EVP_DigestVerify` against a **public key compiled into the binary**. Then check the tarball's SHA-256 (`EVP_sha256`) against the signed list. A SHA-256 from the same release only detects corruption, not a compromised release, which is why the signature check comes first. No new dependency, since OpenSSL is already linked. GitHub build-provenance attestations are also published for users who run `gh attestation verify`.
4. Resolve the real path of the running binary: `/proc/self/exe` on Linux, `_NSGetExecutablePath` + `realpath` on macOS. Refuse with a hint if the path is package-managed (`/opt/homebrew/`, `/usr/local/Cellar`, `/nix/store`, `/usr/bin` → "use your package manager").
5. Extract with a minimal in-process tar.gz reader (zlib via vcpkg, or ship the raw binary `.gz` + a separate asset to avoid tar entirely; the latter is simpler). Write to `<dir>/.lol.update.<pid>` **in the same directory** (same filesystem, so rename is atomic), then `fchmod 0755`, `fsync(fd)`, and smoke-test it with `<tmp> --version` and an exact version match.
6. `rename(tmp, target)`, then `fsync(dirfd)`. A running process keeps its old inode, so this is safe on Linux and macOS. On macOS, re-signing is not needed (the CI already signed it). If the directory is not writable, print `sudo lol update` and exit non-zero, and do not leave the temp file behind.
7. Recommended small change: publish **both** `lol-<target>.gz` (single file, used by the updater) and `.tar.gz` (humans, with LICENSE), so the updater never needs a tar parser.

## 8. TLS gotchas with statically linked OpenSSL (must handle)

- Its `OPENSSLDIR` points into the vcpkg build tree, so the default CA paths do not exist on user machines. **Probe in order:** `$SSL_CERT_FILE`, `$SSL_CERT_DIR`, `/etc/ssl/certs/ca-certificates.crt` (Debian, Ubuntu, Alpine, Arch, Gentoo), `/etc/pki/tls/certs/ca-bundle.crt` (Fedora, RHEL), `/etc/ssl/ca-bundle.pem` (openSUSE), `/etc/ssl/cert.pem` (macOS, Alpine, BSD), `/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem`. Optional last resort: an embedded Mozilla bundle (about 220 KB), refreshed in CI.
- Always set SNI (`SSL_set_tlsext_host_name`) and `ssl::host_name_verification(host)`, use `verify_peer`, and use TLS 1.2 as the minimum.
- Corporate MITM proxies: honor `SSL_CERT_FILE` and add `[network] ca_file` in config.

## 9. Files (ready to adapt; all validated locally)

Validation done: `cmake --list-presets` parses (v6 on 3.28). `CMakeLists.txt` parses and stops at `find_package(Boost)`, as expected without vcpkg. `.clang-format` was applied successfully with clang-format 22. `clang-tidy --verify-config`: no errors. Workflow YAML parses (ruby/yq). `sh -n` passes on the build script. Action versions were checked as latest majors (checkout v7, cache v6, upload-artifact v7, download-artifact v8, attest-build-provenance v4).

**Not verified (no vcpkg/Boost locally, and a full build was not run):** a full configure and build against vcpkg, and that `find_package(Boost CONFIG COMPONENTS asio beast ...)` resolves with vcpkg's per-library Boost configs. If it does not, use `find_package(boost_beast CONFIG)` etc. per library.

Layout:
```
CMakeLists.txt  CMakePresets.json  vcpkg.json  .clang-format  .clang-tidy
cmake/version.hpp.in   ci/build-musl.sh   .github/workflows/release.yml
src/main.cpp  src/boost_impl.cpp  src/lol/{net,provider,tools,store,config,agent,ui,update}/
vcpkg-ports/isocline/  tests/
```

### `vcpkg.json`

```json
{
  "$schema": "https://raw.githubusercontent.com/microsoft/vcpkg-tool/main/docs/vcpkg.schema.json",
  "name": "lol",
  "version-semver": "0.1.0",
  "builtin-baseline": "773a86e49d7871ac9fecb13203558f6ab02161e5",
  "dependencies": [
    { "name": "boost-asio", "features": ["ssl"] },
    "boost-beast",
    "boost-json",
    "boost-process",
    "boost-regex",
    "boost-container",
    "boost-describe",
    "boost-url",
    "openssl",
    { "name": "sqlitecpp", "default-features": false, "features": ["sqlite"] },
    "cli11",
    "fmt",
    "spdlog",
    "tomlplusplus",
    "md4c",
    { "name": "mimalloc", "platform": "linux" }
  ],
  "features": {
    "tests": { "description": "Unit tests", "dependencies": ["catch2"] }
  }
}
```

### `CMakeLists.txt`

```cmake
cmake_minimum_required(VERSION 3.28)

project(lol VERSION 0.1.0 DESCRIPTION "terminal AI coding agent" LANGUAGES C CXX)

# ---- options -------------------------------------------------------------
option(LOL_BUILD_TESTS   "Build unit tests"                          ON)
option(LOL_WERROR        "Treat warnings as errors (CI)"             OFF)
option(LOL_USE_MOLD      "Link with mold (Linux dev builds)"         OFF)
option(LOL_FULLY_STATIC  "Fully static binary (musl/Alpine only)"    OFF)
set(LOL_SANITIZE "" CACHE STRING "Sanitizers, e.g. address,undefined or thread")
set(LOL_VERSION_STRING "${PROJECT_VERSION}-dev" CACHE STRING "Version baked into the binary (CI passes the tag)")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE OFF)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
  message(FATAL_ERROR "In-source builds are not allowed; use a preset: cmake --preset debug")
endif()

# ---- dependencies (all from vcpkg manifest; see vcpkg.json) --------------
find_package(Boost 1.92 CONFIG REQUIRED COMPONENTS asio beast json process regex container describe url)
find_package(OpenSSL REQUIRED)
find_package(SQLiteCpp CONFIG REQUIRED)
find_package(CLI11 CONFIG REQUIRED)
find_package(fmt CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(tomlplusplus CONFIG REQUIRED)
find_package(md4c CONFIG REQUIRED)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(mimalloc CONFIG REQUIRED)
endif()

# isocline: vcpkg overlay port (vcpkg-ports/isocline), not in the registry
find_package(isocline CONFIG REQUIRED)

# ---- shared compile settings ---------------------------------------------
add_library(lol_options INTERFACE)
target_compile_options(lol_options INTERFACE
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
    -Wnon-virtual-dtor -Wold-style-cast -Wcast-align -Woverloaded-virtual
    -Wnull-dereference -Wdouble-promotion -Wimplicit-fallthrough
    -fno-omit-frame-pointer>
  $<$<CXX_COMPILER_ID:GNU>:-Wduplicated-cond -Wlogical-op -Wuseless-cast>
  $<$<BOOL:${LOL_WERROR}>:-Werror>)
target_compile_definitions(lol_options INTERFACE
  BOOST_ASIO_NO_DEPRECATED
  BOOST_ASIO_SEPARATE_COMPILATION      # asio/beast impl compiled once, in src/boost_impl.cpp
  BOOST_BEAST_SEPARATE_COMPILATION
  BOOST_BEAST_USE_STD_STRING_VIEW
  BOOST_PROCESS_VERSION=2
  $<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>
  $<$<CONFIG:Debug>:_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_DEBUG>)

if(LOL_SANITIZE)
  target_compile_options(lol_options INTERFACE -fsanitize=${LOL_SANITIZE} -fno-sanitize-recover=undefined)
  target_link_options(lol_options INTERFACE -fsanitize=${LOL_SANITIZE})
endif()

if(LOL_USE_MOLD AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # CMake >= 3.29 could use CMAKE_LINKER_TYPE=MOLD; this works on 3.28 too.
  target_link_options(lol_options INTERFACE -fuse-ld=mold)
endif()

# ---- core library (everything testable lives here) -----------------------
configure_file(cmake/version.hpp.in ${CMAKE_BINARY_DIR}/generated/lol/version.hpp @ONLY)

add_library(lol_core STATIC
  src/boost_impl.cpp          # #include <boost/asio/impl/src.hpp>, <boost/asio/ssl/impl/src.hpp>, <boost/beast/src.hpp>
  src/lol/net/https_client.cpp
  src/lol/net/sse.cpp
  src/lol/provider/openai.cpp
  src/lol/provider/anthropic.cpp
  src/lol/tools/bash.cpp
  src/lol/tools/files.cpp
  src/lol/tools/search.cpp
  src/lol/store/db.cpp
  src/lol/config/config.cpp
  src/lol/agent/agent.cpp
  src/lol/ui/repl.cpp
  src/lol/ui/markdown.cpp
  src/lol/update/self_update.cpp)
target_include_directories(lol_core PUBLIC src ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(lol_core
  PUBLIC  lol_options
          Boost::asio Boost::beast Boost::json Boost::process Boost::regex
          Boost::container Boost::describe Boost::url
          OpenSSL::SSL OpenSSL::Crypto
          SQLiteCpp fmt::fmt spdlog::spdlog tomlplusplus::tomlplusplus md4c::md4c
  PRIVATE isocline::isocline)
target_precompile_headers(lol_core PRIVATE
  <boost/asio.hpp> <boost/asio/ssl.hpp> <boost/beast/http.hpp> <boost/json.hpp>
  <fmt/format.h> <spdlog/spdlog.h> <expected> <string> <vector>)

# ---- executable ------------------------------------------------------------
add_executable(lol src/main.cpp)
target_link_libraries(lol PRIVATE lol_core CLI11::CLI11)
if(TARGET mimalloc-static)
  target_link_libraries(lol PRIVATE mimalloc-static)   # musl malloc is slow; mimalloc overrides it
endif()

if(LOL_FULLY_STATIC)
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "LOL_FULLY_STATIC is Linux/musl only")
  endif()
  target_link_options(lol PRIVATE -static)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_link_options(lol PRIVATE -static-libstdc++ -static-libgcc)
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Release")
  if(APPLE)
    target_link_options(lol PRIVATE -Wl,-dead_strip)
  else()
    target_link_options(lol PRIVATE -Wl,--gc-sections -Wl,-O1 -Wl,--as-needed)
    target_compile_options(lol_options INTERFACE -ffunction-sections -fdata-sections)
  endif()
endif()

include(GNUInstallDirs)
install(TARGETS lol RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# ---- tests -----------------------------------------------------------------
if(LOL_BUILD_TESTS)
  enable_testing()
  find_package(Catch2 3 CONFIG REQUIRED)
  include(Catch)
  add_executable(lol_tests
    tests/sse_test.cpp tests/config_test.cpp tests/tools_test.cpp tests/db_test.cpp)
  target_link_libraries(lol_tests PRIVATE lol_core Catch2::Catch2WithMain)
  catch_discover_tests(lol_tests DISCOVERY_MODE PRE_TEST)
endif()

# ---- dev targets -------------------------------------------------------------
find_program(CLANG_FORMAT clang-format)
if(CLANG_FORMAT)
  file(GLOB_RECURSE LOL_ALL_SOURCES CONFIGURE_DEPENDS src/*.cpp src/*.hpp tests/*.cpp)
  add_custom_target(format       COMMAND ${CLANG_FORMAT} -i ${LOL_ALL_SOURCES})
  add_custom_target(format-check COMMAND ${CLANG_FORMAT} --dry-run --Werror ${LOL_ALL_SOURCES})
endif()
```

### `CMakePresets.json`

```json
{
  "version": 6,
  "cmakeMinimumRequired": { "major": 3, "minor": 28, "patch": 0 },
  "configurePresets": [
    {
      "name": "base",
      "hidden": true,
      "generator": "Ninja",
      "binaryDir": "${sourceDir}/build/${presetName}",
      "toolchainFile": "$env{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake",
      "cacheVariables": {
        "CMAKE_EXPORT_COMPILE_COMMANDS": "ON",
        "CMAKE_C_COMPILER_LAUNCHER": "ccache",
        "CMAKE_CXX_COMPILER_LAUNCHER": "ccache",
        "VCPKG_INSTALLED_DIR": "${sourceDir}/build/vcpkg_installed"
      }
    },
    {
      "name": "debug",
      "displayName": "Debug (fast iteration, mold on Linux)",
      "inherits": "base",
      "cacheVariables": { "CMAKE_BUILD_TYPE": "Debug", "LOL_USE_MOLD": "ON", "VCPKG_MANIFEST_FEATURES": "tests" }
    },
    {
      "name": "release",
      "displayName": "Release (O2 + LTO, host libc)",
      "inherits": "base",
      "cacheVariables": { "CMAKE_BUILD_TYPE": "Release", "CMAKE_INTERPROCEDURAL_OPTIMIZATION": "ON", "VCPKG_MANIFEST_FEATURES": "tests" }
    },
    {
      "name": "asan",
      "displayName": "ASan + UBSan",
      "inherits": "debug",
      "cacheVariables": { "LOL_SANITIZE": "address,undefined", "CMAKE_BUILD_TYPE": "RelWithDebInfo" }
    },
    {
      "name": "tsan",
      "displayName": "TSan (subagent concurrency)",
      "inherits": "debug",
      "cacheVariables": { "LOL_SANITIZE": "thread", "CMAKE_BUILD_TYPE": "RelWithDebInfo" }
    },
    {
      "name": "dist-linux",
      "displayName": "Distribution: fully static musl (run inside Alpine)",
      "inherits": "release",
      "cacheVariables": { "LOL_FULLY_STATIC": "ON", "LOL_BUILD_TESTS": "OFF", "VCPKG_MANIFEST_FEATURES": "" }
    },
    {
      "name": "dist-macos",
      "displayName": "Distribution: macOS arm64 (static deps, system libc++)",
      "inherits": "release",
      "condition": { "type": "equals", "lhs": "${hostSystemName}", "rhs": "Darwin" },
      "cacheVariables": {
        "VCPKG_TARGET_TRIPLET": "arm64-osx",
        "CMAKE_OSX_ARCHITECTURES": "arm64",
        "CMAKE_OSX_DEPLOYMENT_TARGET": "14.0",
        "LOL_BUILD_TESTS": "OFF",
        "VCPKG_MANIFEST_FEATURES": ""
      }
    }
  ],
  "buildPresets": [
    { "name": "debug", "configurePreset": "debug" },
    { "name": "release", "configurePreset": "release" },
    { "name": "asan", "configurePreset": "asan" },
    { "name": "tsan", "configurePreset": "tsan" },
    { "name": "dist-linux", "configurePreset": "dist-linux" },
    { "name": "dist-macos", "configurePreset": "dist-macos" }
  ],
  "testPresets": [
    { "name": "base", "hidden": true, "output": { "outputOnFailure": true }, "execution": { "jobs": 0, "timeout": 120 } },
    { "name": "debug", "inherits": "base", "configurePreset": "debug" },
    { "name": "asan",  "inherits": "base", "configurePreset": "asan",
      "environment": { "ASAN_OPTIONS": "detect_leaks=1:abort_on_error=1", "UBSAN_OPTIONS": "print_stacktrace=1:halt_on_error=1" } },
    { "name": "tsan",  "inherits": "base", "configurePreset": "tsan", "environment": { "TSAN_OPTIONS": "halt_on_error=1" } }
  ],
  "workflowPresets": [
    { "name": "ci", "steps": [ { "type": "configure", "name": "asan" }, { "type": "build", "name": "asan" }, { "type": "test", "name": "asan" } ] }
  ]
}
```

### `cmake/version.hpp.in`

```cpp
#pragma once
namespace lol {
inline constexpr char kVersion[] = "@LOL_VERSION_STRING@";
}
```

### `.clang-format`

```yaml
---
BasedOnStyle: LLVM
Language: Cpp
Standard: Latest
ColumnLimit: 100
IndentWidth: 4
AccessModifierOffset: -4
PointerAlignment: Left
ReferenceAlignment: Left
QualifierAlignment: Custom
QualifierOrder: [static, inline, constexpr, const, volatile, type]
AllowShortFunctionsOnASingleLine: InlineOnly
AllowShortLambdasOnASingleLine: All
AllowShortIfStatementsOnASingleLine: Never
AlwaysBreakTemplateDeclarations: Yes
BreakBeforeBraces: Attach
BreakConstructorInitializers: BeforeComma
PackConstructorInitializers: NextLine
BinPackArguments: false
BinPackParameters: false
InsertBraces: true
InsertNewlineAtEOF: true
RemoveSemicolon: true
SeparateDefinitionBlocks: Always
FixNamespaceComments: true
NamespaceIndentation: None
SortIncludes: CaseSensitive
IncludeBlocks: Regroup
IncludeCategories:
  - Regex: '^"lol/'
    Priority: 1
  - Regex: '^<(boost|fmt|spdlog|CLI|toml\+\+|SQLiteCpp|isocline|md4c|catch2)'
    Priority: 3
  - Regex: '^<[a-z_]+>$'
    Priority: 4
  - Regex: '.*'
    Priority: 2
...
```

### `.clang-tidy`

```yaml
---
Checks: >
  -*,
  bugprone-*,
  -bugprone-easily-swappable-parameters,
  -bugprone-exception-escape,
  cert-err33-c,
  cert-err58-cpp,
  clang-analyzer-*,
  concurrency-*,
  cppcoreguidelines-*,
  -cppcoreguidelines-avoid-magic-numbers,
  -cppcoreguidelines-pro-bounds-pointer-arithmetic,
  -cppcoreguidelines-pro-type-reinterpret-cast,
  -cppcoreguidelines-pro-type-vararg,
  -cppcoreguidelines-avoid-const-or-ref-data-members,
  -cppcoreguidelines-avoid-reference-coroutine-parameters,
  misc-*,
  -misc-include-cleaner,
  -misc-non-private-member-variables-in-classes,
  -misc-no-recursion,
  modernize-*,
  -modernize-use-trailing-return-type,
  performance-*,
  portability-*,
  readability-*,
  -readability-identifier-length,
  -readability-magic-numbers,
  -readability-function-cognitive-complexity
WarningsAsErrors: 'bugprone-*,clang-analyzer-*,concurrency-*,cppcoreguidelines-avoid-capturing-lambda-coroutines,performance-move-const-arg'
HeaderFilterRegex: '^.*/(src|include|tests)/.*'
FormatStyle: file
CheckOptions:
  - { key: readability-identifier-naming.NamespaceCase,        value: lower_case }
  - { key: readability-identifier-naming.ClassCase,            value: CamelCase }
  - { key: readability-identifier-naming.StructCase,           value: CamelCase }
  - { key: readability-identifier-naming.FunctionCase,         value: lower_case }
  - { key: readability-identifier-naming.VariableCase,         value: lower_case }
  - { key: readability-identifier-naming.PrivateMemberSuffix,  value: _ }
  - { key: readability-identifier-naming.ConstexprVariableCase, value: CamelCase }
  - { key: readability-identifier-naming.ConstexprVariablePrefix, value: k }
  - { key: modernize-use-std-print.ReplacementPrintFunction,   value: 'std::print' }
  - { key: performance-unnecessary-value-param.AllowedTypes,   value: 'std::shared_ptr;boost::asio::.*' }
...
```

### `ci/build-musl.sh`

```sh
#!/bin/sh
# Runs INSIDE alpine:3.23+ (GCC 15, musl). Produces build/dist-linux/lol, fully static.
set -eu
apk add --no-cache build-base cmake ninja-build git curl zip unzip tar pkgconf linux-headers perl bash ccache jq file
export VCPKG_FORCE_SYSTEM_BINARIES=1          # required on musl + arm64
export VCPKG_ROOT=/opt/vcpkg
[ -d "$VCPKG_ROOT" ] || git clone --filter=blob:none https://github.com/microsoft/vcpkg "$VCPKG_ROOT"
git -C "$VCPKG_ROOT" checkout -q "$(jq -r '."builtin-baseline"' vcpkg.json 2>/dev/null || echo master)"
"$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics
cmake --preset dist-linux -DLOL_VERSION_STRING="${LOL_VERSION:?}"
cmake --build --preset dist-linux
file build/dist-linux/lol | grep -q 'statically linked'
strip build/dist-linux/lol
build/dist-linux/lol --version
```

### `.github/workflows/release.yml`

```yaml
name: release
on:
  push:
    tags: ["v*.*.*"]
permissions:
  contents: write        # create release
  id-token: write        # build provenance attestation
  attestations: write
env:
  VCPKG_BINARY_SOURCES: "clear;files,${{ github.workspace }}/.vcpkg-cache,readwrite"

jobs:
  build:
    strategy:
      fail-fast: true
      matrix:
        include:
          - { target: linux-x86_64,  runner: ubuntu-24.04,     kind: musl }
          - { target: linux-aarch64, runner: ubuntu-24.04-arm, kind: musl }
          - { target: macos-arm64,   runner: macos-26,         kind: macos }
    runs-on: ${{ matrix.runner }}
    steps:
      - uses: actions/checkout@v7
      - uses: actions/cache@v6
        with:
          path: .vcpkg-cache
          key: vcpkg-${{ matrix.target }}-${{ hashFiles('vcpkg.json') }}
          restore-keys: vcpkg-${{ matrix.target }}-
      - name: Build (Alpine/musl, fully static)
        if: matrix.kind == 'musl'
        run: |
          docker run --rm -v "$PWD:/src" -w /src \
            -e LOL_VERSION="${GITHUB_REF_NAME#v}" \
            -e VCPKG_BINARY_SOURCES="clear;files,/src/.vcpkg-cache,readwrite" \
            alpine:3.23 sh ci/build-musl.sh
          sudo chown -R "$(id -u)" build .vcpkg-cache
      - name: Build (macOS arm64)
        if: matrix.kind == 'macos'
        run: |
          git clone --filter=blob:none https://github.com/microsoft/vcpkg "$RUNNER_TEMP/vcpkg"
          git -C "$RUNNER_TEMP/vcpkg" checkout -q "$(jq -r '."builtin-baseline"' vcpkg.json)"
          "$RUNNER_TEMP/vcpkg/bootstrap-vcpkg.sh" -disableMetrics
          export VCPKG_ROOT="$RUNNER_TEMP/vcpkg"
          brew install ccache ninja
          cmake --preset dist-macos -DLOL_VERSION_STRING="${GITHUB_REF_NAME#v}"
          cmake --build --preset dist-macos
          otool -L build/dist-macos/lol      # expect only libSystem + libc++
          strip build/dist-macos/lol && codesign --force -s - build/dist-macos/lol
      - name: Package
        run: |
          bin=$(ls build/dist-*/lol)
          name="lol-${GITHUB_REF_NAME#v}-${{ matrix.target }}"
          mkdir -p "dist/$name" && cp "$bin" LICENSE README.md "dist/$name/"
          tar -C dist -czf "dist/$name.tar.gz" "$name"
      - uses: actions/upload-artifact@v7
        with: { name: "${{ matrix.target }}", path: "dist/*.tar.gz" }

  publish:
    needs: build
    runs-on: ubuntu-24.04
    steps:
      - uses: actions/download-artifact@v8
        with: { path: dist, merge-multiple: true }
      - name: Checksums + signature
        env: { LOL_SIGNING_KEY: "${{ secrets.LOL_ED25519_PRIVATE_PEM }}" }
        run: |
          cd dist
          sha256sum *.tar.gz > SHA256SUMS
          printf '%s\n' "$LOL_SIGNING_KEY" > /tmp/k.pem
          openssl pkeyutl -sign -rawin -inkey /tmp/k.pem -in SHA256SUMS -out SHA256SUMS.sig
          rm /tmp/k.pem
      - uses: actions/attest-build-provenance@v4
        with: { subject-path: "dist/*.tar.gz" }
      - name: Create release
        env: { GH_TOKEN: "${{ github.token }}" }
        run: gh release create "$GITHUB_REF_NAME" dist/* --repo "$GITHUB_REPOSITORY" --generate-notes --verify-tag
```

### `src/boost_impl.cpp`

```cpp
// The only TU that compiles Asio/Beast implementations (BOOST_*_SEPARATE_COMPILATION).
#include <boost/asio/impl/src.hpp>
#include <boost/asio/ssl/impl/src.hpp>
#include <boost/beast/src.hpp>
```

## 10. Open decisions / follow-ups

- Bump the vcpkg baseline when Boost 1.93 lands (JSON `use_category` and Beast cancellation fixes).
- Proxy support (CONNECT) and redirect handling in the Beast client are in-scope work for v0.1. Without them, corporate users and `lol update` break.
- Decide whether to ship an embedded CA bundle fallback.
- Add CI jobs beyond release: PR workflow on `ubuntu-24.04` with `asan` (GCC) + `clang-22 + libc++` build + `format-check` + `run-clang-tidy`, and `macos-26` debug build.
- Generate the Ed25519 release key (`openssl genpkey -algorithm ed25519`), store the private PEM as the `LOL_ED25519_PRIVATE_PEM` secret, and embed the public key in `src/lol/update/`.
- Local box: install vcpkg (`VCPKG_ROOT`), cmake ≥ 3.30 and optionally `libc++-22-dev` via a `pc` module.
