#include "lol/app/kv_cache.hpp"
#include "lol/app/log.hpp"
#include "lol/app/new_release.hpp"
#include "lol/config/scrub.hpp"
#include "lol/store/db.hpp"

#include "support/process_state.hpp"
#include "support/tools_fakes.hpp"
#include "support/update_fakes.hpp"
#include <signal.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <future>
#include <latch>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace std::chrono_literals;
namespace applog = lol::app::log;
namespace update = lol::update;
namespace fake = lol::update::test;
using lol::test::poll_until;
using lol::test::ScopedEnv;

namespace {

constexpr std::string_view kAvailable = "lol 1.12.0 available · lol update";

// lol 1.11.0 at <tmp>/bin/lol, a script: `lol update` does `on_update` and is counted, `lol
// --version` answers. The release, 1.12.0, is on the fake API; what the script installs is `next`.
struct Installed {
    fake::TempDir tmp;
    std::filesystem::path dir = tmp.path() / "bin";
    std::filesystem::path exe = dir / "lol";
    std::filesystem::path next = tmp.path() / "next";
    std::filesystem::path runs = tmp.path() / "runs";
    fake::TestSigner signer;
    fake::FakeHttp http;
    fake::MemoryKv kv;
    std::string current = "1.11.0";
    std::chrono::system_clock::time_point now{
        std::chrono::sys_days{std::chrono::year{2026} / 12 / 26}};
    std::string old;

    explicit Installed(std::string_view on_update) {
        std::filesystem::create_directories(dir);
        old = std::format("#!/bin/sh\nif [ \"$1\" = --version ]; then echo 'lol 1.11.0'; exit; fi\n"
                          "echo \"$@\" >> '{}'\n{}\n",
                          runs.string(),
                          on_update);
        fake::write_file(exe, old, 0755);
        fake::write_file(next, fake::fake_binary("1.12.0"), 0755);
        latest("1.12.0");
        applog::close(); // what another case logged
        REQUIRE(
            applog::open(tmp.path() / "logs", lol::config::Scrubber{std::vector<std::string>{}}));
    }

    ~Installed() { applog::close(); }

    Installed(const Installed&) = delete;
    Installed& operator=(const Installed&) = delete;
    Installed(Installed&&) = delete;
    Installed& operator=(Installed&&) = delete;

    void latest(std::string_view version) {
        fake::FakeRelease{.version = std::string{version}, .binary = "x"}.publish(http, signer);
    }

    [[nodiscard]] std::optional<std::string> line(const std::stop_token& stop = {}) {
        return lol::app::new_release_line(
            {.current_version = current, .now = now, .api = fake::kApi}, exe, kv, http, stop);
    }

    // The arguments of each `lol update` so far, a line each.
    [[nodiscard]] std::string ran() const {
        return std::filesystem::exists(runs) ? fake::read_file(runs) : "";
    }

    [[nodiscard]] std::string logged() const {
        return fake::read_file(tmp.path() / "logs" / "lol.log");
    }

    void untouched() const {
        CHECK(fake::read_file(exe) == old);
        CHECK(fake::listing(dir) == std::vector<std::string>{"lol"});
    }
};

} // namespace

TEST_CASE(
    "new release: an update that fails leaves the old lol, the line of old and why in the log",
    "[app]") {
    Installed f("echo 'downloading lol 1.12.0' >&2\n"
                "printf 'lol: cannot write: disk full\\nfix: free 20 MB there\\n' >&2\nexit 1");
    CHECK(f.line() == kAvailable);
    CHECK(f.ran() == "update\n");
    CHECK(f.logged().contains("cannot write: disk full"));
    f.untouched();

    SECTION("and is not tried again at every start, only once a day") {
        f.now += 1h;
        CHECK(f.line() == kAvailable);
        f.now += 22h;
        CHECK(f.line() == kAvailable);
        CHECK(f.ran() == "update\n");
        f.now += 2h;
        CHECK(f.line() == kAvailable);
        CHECK(f.ran() == "update\nupdate\n");
    }
    SECTION("but a release after that one is") {
        f.now += 25h;
        f.latest("1.12.1");
        CHECK(f.line() == "lol 1.12.1 available · lol update");
        CHECK(f.ran() == "update\nupdate\n");
    }
}

TEST_CASE("new release: an update that says it worked and did not is no success", "[app]") {
    Installed f("exit 0"); // the file is still the old one
    CHECK(f.line() == kAvailable);
    CHECK(f.logged().contains("is still 1.11.0"));
    f.untouched();
}

TEST_CASE("new release: a lol that cannot be started is no success", "[app]") {
    Installed f("exit 0");
    std::filesystem::permissions(f.exe, std::filesystem::perms::owner_read);
    CHECK(f.line() == kAvailable);
    CHECK(f.logged().contains("Permission denied"));
}

TEST_CASE("new release: no line, and nothing installed, when there is none or nobody answers",
          "[app]") {
    Installed f("exit 1");
    SECTION("the newest is this one") {
        f.latest("1.11.0");
    }
    SECTION("offline") {
        f.http.fail(std::format("{}/releases/latest", fake::kApi),
                    {.code = update::Code::network, .message = "no route to host", .fix = {}});
    }
    CHECK(f.line() == std::nullopt);
    CHECK(f.ran().empty());
}

TEST_CASE("new release: what lol leaves to the user has the line and no attempt", "[app]") {
    Installed f("exit 1");
    std::string want{kAvailable};
    std::optional<fake::ReadOnlyDir> read_only;
    SECTION("a build by hand") {
        f.current = "1.11.0-dev";
    }
    SECTION("another major version") {
        f.latest("2.0.0");
        want = "lol 2.0.0 available · lol update";
    }
    SECTION("a package manager's binary") {
        f.exe = "/nix/store/abc-lol/bin/lol";
    }
    SECTION("a directory it cannot write") {
        if (::geteuid() == 0) {
            SKIP("root writes anywhere");
        }
        read_only.emplace(f.dir);
    }
    CHECK(f.line() == want);
    CHECK(f.ran().empty());
    CHECK_FALSE(f.kv.values().contains(update::tried_key(f.exe)));
}

TEST_CASE("new release: installed by `lol update`, the line names what the next start runs",
          "[app]") {
    // By the time it asks, there may be a newer one than the check saw.
    Installed f("cp ../next lol.new && mv lol.new lol; echo 'lol 1.11.0 → 1.12.1'");
    f.old = std::format("#!/bin/sh\ncd '{}'\n{}", f.dir.string(), f.old);
    fake::write_file(f.exe, f.old, 0755);
    fake::write_file(f.next, fake::fake_binary("1.12.1"), 0755);
    CHECK(f.line() == "lol 1.12.1 installed · the next start has it");
    CHECK(f.ran() == "update\n");
    CHECK(f.logged().contains("update: lol 1.11.0 → 1.12.1\n"));
    CHECK(fake::read_file(f.exe) == fake::fake_binary("1.12.1"));
    CHECK(fake::listing(f.dir) == std::vector<std::string>{"lol"});
}

TEST_CASE("new release: its `lol update` gets the way out of this network and no key", "[app]") {
    const ScopedEnv env{{"ANTHROPIC_API_KEY", "a-key"},
                        {"GITHUB_TOKEN", "a-token"},
                        {"HTTPS_PROXY", "http://proxy.test:3128"},
                        {"SSL_CERT_FILE", "/etc/our-ca.pem"}};
    Installed f(
        "env > ../env; [ -t 0 ] || [ -t 1 ] || [ -t 2 ] || echo none > ../terminal; exit 1");
    f.old = std::format("#!/bin/sh\ncd '{}'\n{}", f.dir.string(), f.old);
    fake::write_file(f.exe, f.old, 0755);
    CHECK(f.line() == kAvailable);
    const auto got = fake::read_file(f.tmp.path() / "env");
    INFO(got);
    CHECK(got.contains("HTTPS_PROXY=http://proxy.test:3128\n"));
    CHECK(got.contains("SSL_CERT_FILE=/etc/our-ca.pem\n"));
    CHECK(got.contains(std::format("{}=1800\n", update::kUnaskedEnv))); // it ends itself then
    CHECK_FALSE(got.contains("ANTHROPIC"));
    CHECK_FALSE(got.contains("GITHUB_TOKEN"));
    CHECK(std::filesystem::exists(f.tmp.path() / "terminal"));
}

TEST_CASE("new release: leaving ends an update under way at once, with its half file", "[app]") {
    Installed f("echo $$ > \"${0%/*}/../pid\"; echo half > \"${0%/*}/.lol.update.$$\"\n"
                "exec sleep 60");
    std::stop_source leaving;
    auto line = std::async(std::launch::async, [&] { return f.line(leaving.get_token()); });
    const bool begun = poll_until([&] { return fake::listing(f.dir).size() == 2; });
    const auto left = std::chrono::steady_clock::now();
    leaving.request_stop();
    CHECK(line.get() == std::nullopt); // no word over a screen that closes
    CHECK(std::chrono::steady_clock::now() - left < 2s);
    REQUIRE(begun);
    const auto pid = static_cast<pid_t>(std::stol(fake::read_file(f.tmp.path() / "pid")));
    CHECK(::kill(pid, 0) != 0); // reaped, not only killed
    f.untouched();

    // It was lol that ended it: no try, so the next start has one.
    fake::write_file(f.exe, fake::fake_binary("1.12.0"), 0755);
    CHECK(f.line() == "lol 1.12.0 installed · the next start has it");
}

TEST_CASE("new release: an update killed by somebody else was the day's try", "[app]") {
    Installed f("kill -9 $$"); // out of memory: not at every start again
    CHECK(f.line() == kAvailable);
    f.now += 1h;
    CHECK(f.line() == kAvailable);
    CHECK(f.ran() == "update\n");
}

TEST_CASE("new release: an update that somebody else's overtook is installed all the same",
          "[app]") {
    Installed f("cp ../next lol.new && mv lol.new lol\n"
                "echo 'lol: another update was quicker' >&2; exit 1");
    f.old = std::format("#!/bin/sh\ncd '{}'\n{}", f.dir.string(), f.old);
    fake::write_file(f.exe, f.old, 0755);
    fake::write_file(f.next, fake::fake_binary("1.13.0"), 0755);
    CHECK(f.line() == "lol 1.13.0 installed · the next start has it");
    CHECK(f.logged().contains("another update was quicker"));
}

TEST_CASE("new release: of many lols that start together, one takes the try", "[app]") {
    const fake::TempDir tmp;
    const auto path = tmp.path() / "lol.db";
    REQUIRE(lol::store::Db::open(path)); // made before the others come
    const update::PassiveOptions options{.current_version = "1.11.0",
                                         .now = std::chrono::system_clock::now()};
    constexpr int kLols = 8;
    std::latch together{kLols};
    std::vector<std::future<std::optional<update::Try>>> lols;
    lols.reserve(kLols);
    for (int i = 0; i < kLols; ++i) {
        lols.push_back(std::async(std::launch::async, [&] {
            lol::app::DbUpdateKv kv{lol::store::Db::open(path).value()};
            together.arrive_and_wait();
            return update::take_try(options, "1.12.0", "/opt/lol/lol", kv).value();
        }));
    }
    std::vector<update::Try> taken;
    for (auto& lol : lols) {
        if (auto mine = lol.get()) {
            taken.push_back(std::move(*mine));
        }
    }
    REQUIRE(taken.size() == 1);
    lol::app::DbUpdateKv kv{lol::store::Db::open(path).value()};
    CHECK(kv.get(taken.front().key).value() == taken.front().claim);
    REQUIRE(update::give_back_try(taken.front(), kv));
    CHECK(update::take_try(options, "1.12.0", "/opt/lol/lol", kv).value());
}

TEST_CASE("new release: a try that cannot be noted first is not made", "[app]") {
    Installed f("exit 1"); // else a lol that is killed meanwhile downloads at every start
    f.kv.refuse(update::tried_key(f.exe));
    CHECK(f.line() == kAvailable);
    CHECK(f.ran().empty());
    CHECK(f.logged().contains("database is locked"));
}

TEST_CASE("newer in place: only a lol that says it is newer, and says it in time", "[app]") {
    const fake::TempDir tmp;
    const auto exe = tmp.path() / "lol";
    CHECK_FALSE(lol::app::newer_in_place(exe, "1.11.0")); // it was removed
    const auto says = [&](std::string_view script) {
        fake::write_file(exe, std::format("#!/bin/sh\n{}\n", script), 0755);
        const auto newer = lol::app::newer_in_place(exe, "1.11.0");
        return newer ? newer->version : "none";
    };
    CHECK(says("echo 'lol 1.11.0'") == "none");
    CHECK(says("echo 'lol 1.10.9'") == "none");
    CHECK(says("echo 'lol 1.12.0'; exit 1") == "none");
    CHECK(says("echo 'something 2.0.0'") == "none");
    CHECK(says("echo 'lol soon'") == "none");
    CHECK(says("[ \"$*\" = --version ] && [ ! -t 0 ] && echo 'lol 1.12.0'") == "1.12.0");
    const auto asked = std::chrono::steady_clock::now();
    CHECK(says("exec sleep 30") == "none");
    CHECK(std::chrono::steady_clock::now() - asked < 10s);
}

TEST_CASE("newer in place: it is `lol` only where PATH says so", "[app]") {
    const fake::TempDir tmp;
    const auto exe = tmp.path() / "my own" / "lol";
    const auto other = tmp.path() / "other";
    const auto linked = tmp.path() / "linked";
    for (const auto& dir : {exe.parent_path(), other, linked}) {
        std::filesystem::create_directory(dir);
    }
    fake::write_file(exe, fake::fake_binary("1.12.0"), 0755);
    fake::write_file(other / "lol", fake::fake_binary("1.12.0"), 0755); // as new, and not this one
    std::filesystem::create_symlink(exe, linked / "lol");
    const auto command = [&](const std::filesystem::path& on_path) {
        const auto path = std::format("{}:/usr/bin:/bin", on_path.string());
        const ScopedEnv env{{"PATH", path.c_str()}};
        return lol::app::newer_in_place(exe, "1.11.0").value().command;
    };
    CHECK(command(other) == std::format("'{}'", exe.string()));
    CHECK(command(tmp.path() / "nowhere") == std::format("'{}'", exe.string()));
    CHECK(command(exe.parent_path()) == "lol");
    CHECK(command(linked) == "lol");
}
