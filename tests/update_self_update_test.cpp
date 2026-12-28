#include "lol/update/replace.hpp"
#include "lol/update/self_update.hpp"

#include "support/update_fakes.hpp"
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

using namespace lol::update;
using test::FakeHttp;
using test::FakeRelease;
using test::TempDir;
using test::TestSigner;

namespace {

constexpr std::string_view kOld = "0.1.0";
constexpr std::string_view kOldBinary = "#!/bin/sh\necho 'lol 0.1.0'\n"; // fake_binary(kOld)

// An installed lol at <tmp>/bin/lol, updated through the fakes with a test release key.
struct Fixture {
    TempDir tmp;
    std::filesystem::path dir = tmp.path() / "bin";
    std::filesystem::path exe = dir / "lol";
    TestSigner signer;
    FakeHttp http;

    Fixture() {
        std::filesystem::create_directories(dir);
        test::write_file(exe, kOldBinary, 0755);
    }

    [[nodiscard]] Options options() const {
        return Options{.current_version = kOld,
                       .exe = exe,
                       .pre = false,
                       .target = kTarget,
                       .public_key = signer.public_key(),
                       .api = test::kApi,
                       .smoke_timeout = std::chrono::milliseconds{5000}};
    }

    [[nodiscard]] Error fails() {
        auto r = self_update(options(), http);
        REQUIRE(!r.has_value());
        return r.error();
    }

    // The installed binary is untouched and nothing else is in its directory.
    void untouched() const {
        CHECK(test::read_file(exe) == kOldBinary);
        CHECK(test::listing(dir) == std::vector<std::string>{"lol"});
    }
};

FakeRelease newer() {
    return FakeRelease{.version = "0.2.0", .binary = test::fake_binary("0.2.0")};
}

} // namespace

TEST_CASE("update refuses a release whose SHA256SUMS signature is wrong", "[update]") {
    Fixture f;
    SECTION("signed by another key") {
        newer().publish(f.http, TestSigner{});
    }
    SECTION("sums edited after signing") {
        newer().publish(f.http, f.signer, [](auto& assets) { assets["SHA256SUMS"] += "\n"; });
    }
    SECTION("signature missing") {
        newer().publish(f.http, f.signer, [](auto& assets) { assets.erase("SHA256SUMS.sig"); });
    }
    const auto e = f.fails();
    CHECK((e.code == Code::bad_signature || e.code == Code::no_asset));
    CHECK(e.fix.contains(kReleasesPage));
    f.untouched();
}

TEST_CASE("update refuses an asset whose sha256 is not the signed one", "[update]") {
    Fixture f;
    const auto asset = binary_asset_name(kTarget);
    newer().publish(f.http, f.signer, [&](auto& assets) {
        const auto evil = test::fake_binary("6.6.6");
        assets[asset] = test::gzip(evil, crc32(evil));
    });
    CHECK(f.fails().code == Code::bad_checksum);
    f.untouched();
}

TEST_CASE("update refuses a release without this target's asset", "[update]") {
    Fixture f;
    auto release = newer();
    release.target = "linux-riscv64";
    release.publish(f.http, f.signer);
    CHECK(f.fails().code == Code::no_asset);
    f.untouched();
}

TEST_CASE("update refuses a corrupt download that matches its checksum", "[update]") {
    Fixture f;
    auto release = newer();
    release.publish(f.http, f.signer);
    // Re-publish with a gzip whose CRC is wrong but whose SHA-256 is the signed one.
    FakeHttp http;
    const auto asset = binary_asset_name(kTarget);
    release.publish(http, f.signer, [&](auto& assets) {
        const auto bad = test::gzip(release.binary, crc32(release.binary) ^ 1U);
        assets[asset] = bad;
        const std::string sums = std::format("{}  {}\n", FakeRelease::sha256(bad), asset);
        assets["SHA256SUMS"] = sums;
        assets["SHA256SUMS.sig"] = f.signer.sign(sums);
    });
    auto r = self_update(f.options(), http);
    REQUIRE(!r.has_value());
    CHECK(r.error().code == Code::corrupt);
    f.untouched();
}

TEST_CASE("update refuses a binary that fails its smoke test, leaving no temp file", "[update]") {
    Fixture f;
    auto release = newer();
    SECTION("wrong version") {
        release.binary = test::fake_binary("0.2.1");
    }
    SECTION("exits non-zero") {
        release.binary = "#!/bin/sh\necho 'lol 0.2.0'\nexit 3\n";
    }
    SECTION("not executable on this machine") {
        release.binary = std::string(64, '\x7f');
    }
    SECTION("hangs") {
        release.binary = "#!/bin/sh\nexec sleep 30\n";
    }
    SECTION("closes stdout, then hangs") {
        release.binary = "#!/bin/sh\necho 'lol 0.2.0'\nexec >&- 2>&-\nexec sleep 30\n";
    }
    release.publish(f.http, f.signer);
    auto options = f.options();
    options.smoke_timeout = std::chrono::milliseconds{500};
    auto r = self_update(options, f.http);
    REQUIRE(!r.has_value());
    CHECK(r.error().code == Code::smoke_failed);
    f.untouched();
}

TEST_CASE("update refuses an unwritable directory with the sudo hint", "[update]") {
    if (::geteuid() == 0) {
        SKIP("root writes anywhere");
    }
    Fixture f;
    newer().publish(f.http, f.signer);
    const auto e = [&] {
        const test::ReadOnlyDir read_only{f.dir};
        return f.fails();
    }();
    CHECK(e.code == Code::not_writable);
    CHECK(e.message == std::format("cannot write {}: Permission denied", f.dir.string()));
    // By its path: sudo's own PATH has no ~/.local/bin.
    CHECK(e.fix == std::format("sudo {} update", f.exe.string()));
    // Fails before downloading anything big.
    CHECK(f.http.requests().size() == 1);
    f.untouched();

    // The line is pasted into a shell.
    const auto odd = f.tmp.path() / "o'brien's $(bin)";
    std::filesystem::create_directory(odd);
    const test::ReadOnlyDir read_only{odd};
    const auto refused = check_writable(odd / "lol");
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().fix.starts_with("sudo '/"));
    CHECK(refused.error().fix.ends_with(R"(/o'\''brien'\''s $(bin)/lol' update)"));
}

TEST_CASE("an update that nobody typed stays within the major version", "[update]") {
    // Whatever the REPL's check saw: the newest release may be another one by now.
    Fixture f;
    const FakeRelease major{.version = "1.0.0", .binary = test::fake_binary("1.0.0")};
    major.publish(f.http, f.signer);
    auto options = f.options();
    options.unasked = true;
    const auto refused = self_update(options, f.http);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == Code::other_major);
    CHECK(refused.error().fix == "lol update");
    CHECK(f.http.requests().size() == 1); // before any download
    f.untouched();

    REQUIRE(self_update(f.options(), f.http).has_value()); // typed, it is what was asked for
    CHECK(test::read_file(f.exe) == major.binary);
}

TEST_CASE("an update that nobody typed takes the next minor version", "[update]") {
    Fixture f;
    newer().publish(f.http, f.signer);
    auto options = f.options();
    options.unasked = true;
    REQUIRE(self_update(options, f.http).has_value());
    CHECK(test::read_file(f.exe) == newer().binary);
}

TEST_CASE("update refuses a package-managed binary", "[update]") {
    Fixture f;
    newer().publish(f.http, f.signer);
    auto options = f.options();
    for (const auto* path : {"/usr/bin/lol",
                             "/nix/store/abc-lol/bin/lol",
                             "/snap/lol/1/lol",
                             "/opt/homebrew/bin/lol",
                             "/var/lib/.linuxbrew/bin/lol"}) {
        INFO(path);
        options.exe = path;
        auto r = self_update(options, f.http);
        REQUIRE(!r.has_value());
        CHECK(r.error().code == Code::package_managed);
    }
    CHECK(!package_manager_of("/usr/local/bin/lol").has_value());
    CHECK(!package_manager_of("/srv/me/.local/bin/lol").has_value());
}

TEST_CASE("update reports network and API failures", "[update]") {
    Fixture f;
    SECTION("API down") {
        f.http.fail(std::format("{}/releases/latest", test::kApi),
                    Error{.code = Code::network, .message = "HTTP 503", .fix = {}});
        CHECK(f.fails().code == Code::network);
    }
    SECTION("asset download fails") {
        newer().publish(f.http, f.signer);
        f.http.fail("https://cdn.test/v0.2.0/" + binary_asset_name(kTarget),
                    Error{.code = Code::network, .message = "connection reset", .fix = {}});
        const auto e = f.fails();
        CHECK(e.code == Code::network);
        CHECK(e.fix == "lol update"); // a second try may do
    }
    SECTION("this build's version is not semver") {
        newer().publish(f.http, f.signer);
        auto options = f.options();
        options.current_version = "dev";
        CHECK(self_update(options, f.http).error().code == Code::bad_release);
    }
    f.untouched();
}

TEST_CASE("update says up to date when the latest release is not newer", "[update]") {
    Fixture f;
    FakeRelease{.version = std::string{kOld}, .binary = std::string{kOldBinary}}.publish(f.http,
                                                                                         f.signer);
    const auto r = self_update(f.options(), f.http);
    REQUIRE(r.has_value());
    REQUIRE(std::holds_alternative<UpToDate>(*r));
    CHECK(describe(*r) == "lol 0.1.0 is up to date\n");
    CHECK(f.http.requests().size() == 1);
    f.untouched();
}

TEST_CASE("update installs a newer release atomically", "[update]") {
    Fixture f;
    const auto release = newer();
    release.publish(f.http, f.signer);
    // A stage left by a killed update (pid that cannot exist) is swept.
    test::write_file(f.dir / ".lol.update.2147483646", "junk", 0600);

    const auto r = self_update(f.options(), f.http);
    REQUIRE(r.has_value());
    const auto& updated = std::get<Updated>(*r);
    CHECK(updated.from == "0.1.0");
    CHECK(updated.to == "0.2.0");
    CHECK(describe(*r) == "lol 0.1.0 → 0.2.0\n## What's changed\n\n* feat: faster\n");
    CHECK(test::read_file(f.exe) == release.binary);
    CHECK(test::listing(f.dir) == std::vector<std::string>{"lol"});
    const auto perms = std::filesystem::status(f.exe).permissions();
    CHECK((perms & std::filesystem::perms::owner_exec) != std::filesystem::perms::none);
    REQUIRE(smoke_test(f.exe, "0.2.0", std::chrono::milliseconds{5000}).has_value());
}

TEST_CASE("update that is in place is a success, though its directory cannot be read", "[update]") {
    if (::geteuid() == 0) {
        SKIP("root reads anywhere");
    }
    Fixture f;
    const auto release = newer();
    release.publish(f.http, f.signer);
    using std::filesystem::perms;
    std::filesystem::permissions(f.dir, perms::owner_write | perms::owner_exec);
    const auto r = self_update(f.options(), f.http);
    std::filesystem::permissions(f.dir, perms::owner_all);
    INFO((r ? std::string{} : r.error().message));
    CHECK(r.has_value());
    CHECK(test::read_file(f.exe) == release.binary);
}

TEST_CASE("update says that it downloads, once it knows what", "[update]") {
    Fixture f;
    newer().publish(f.http, f.signer);
    auto options = f.options();
    std::vector<std::string> said;
    std::size_t asked = 0;
    options.say = [&](std::string_view line) {
        said.emplace_back(line);
        asked = f.http.requests().size();
    };
    REQUIRE(self_update(options, f.http).has_value());
    CHECK(said == std::vector<std::string>{"downloading lol 0.2.0"});
    CHECK(asked == f.http.requests().size() - 1); // before the one that takes the time
    CHECK(std::holds_alternative<UpToDate>(*[&] {
        options.current_version = "0.2.0";
        return self_update(options, f.http);
    }()));
    CHECK(said.size() == 1);
}

TEST_CASE("a slow update never replaces what a quicker one installed", "[update]") {
    Fixture f;
    newer().publish(f.http, f.signer);
    auto options = f.options();
    const auto later = test::fake_binary("0.3.0");
    bool in_place = false;
    std::optional<FileId> replacement;
    const auto record_replacement = [&] {
        REQUIRE(test::read_file(f.exe) == later);
        const auto id = file_at(f.exe);
        REQUIRE(id.has_value());
        replacement = *id;
    };
    // While it downloads 0.2.0: somebody types `lol update`, and 0.3.0 is out by then.
    SECTION("by a rename, as lol and install.sh do it") {
        options.say = [&](std::string_view) {
            test::write_file(f.dir / "other", later, 0755);
            std::filesystem::rename(f.dir / "other", f.exe);
            record_replacement();
        };
    }
    SECTION("into the same file") {
        in_place = true;
        // Same inode and size, so the writes must have distinct mtimes even on a coarse clock.
        std::filesystem::last_write_time(
            f.exe, std::filesystem::last_write_time(f.exe) - std::chrono::hours{24});
        options.say = [&](std::string_view) {
            test::write_file(f.exe, later, 0755);
            record_replacement();
        };
    }
    INFO((in_place ? "in-place overwrite" : "rename"));
    const auto original = file_at(f.exe);
    REQUIRE(original.has_value());
    const auto r = self_update(options, f.http);
    INFO("updater returned: " << (r ? describe(*r) : r.error().message));
    if (!replacement.has_value()) {
        FAIL("replacement identity was not recorded");
        return;
    }
    const auto installed = replacement.value();
    CAPTURE(original->device, installed.device, original->inode, installed.inode);
    CAPTURE(original->size, installed.size, original->modified_ns, installed.modified_ns);
    CHECK(installed.device == original->device);
    if (in_place) {
        CHECK(installed.inode == original->inode);
        CHECK(installed.size == original->size);
        CHECK(installed.modified_ns != original->modified_ns);
    } else {
        CHECK(installed.inode != original->inode);
    }
    CHECK(test::listing(f.dir) == std::vector<std::string>{"lol"});
    CHECK(test::read_file(f.exe) == later);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == Code::overtaken);
    CHECK(r.error().message == std::format("another update of {} was quicker; this one installed "
                                           "nothing",
                                           f.exe.string()));
}

TEST_CASE("a lol that was replaced as its update began is none that the update may replace",
          "[update]") {
    Fixture f;
    newer().publish(f.http, f.signer);
    auto options = f.options();
    // The one that runs is 0.1.0 still; 0.3.0 stands at its path already.
    options.running = f.dir / "running";
    std::filesystem::rename(f.exe, options.running);
    const auto later = test::fake_binary("0.3.0");
    test::write_file(f.exe, later, 0755);
    const auto r = self_update(options, f.http);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == Code::overtaken);
    CHECK(test::read_file(f.exe) == later);
}

TEST_CASE("of two updates that end at once the second looks when the first is through",
          "[update][concurrency]") {
    const TempDir dir;
    const auto exe = dir.path() / "lol";
    test::write_file(exe, "0.1.0", 0755);
    const auto began_with = file_at(exe).value();
    auto slow = StagedBinary::write(dir.path(), "0.2.0").value();
    // The quicker one is between its look and its rename.
    const auto lock = dir.path() / ".lol.update.lock";
    const int held = ::open(lock.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    REQUIRE(::flock(held, LOCK_EX) == 0);
    auto ended = std::async(std::launch::async, [&] { return slow.commit(exe, began_with); });
    CHECK(ended.wait_for(std::chrono::milliseconds{200}) == std::future_status::timeout);
    test::write_file(dir.path() / "other", "0.3.0", 0755);
    std::filesystem::rename(dir.path() / "other", exe);
    std::filesystem::remove(lock);
    ::close(held);
    const auto r = ended.get();
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == Code::overtaken);
    CHECK(test::read_file(exe) == "0.3.0");
    CHECK_FALSE(std::filesystem::exists(lock));
}

TEST_CASE("an update that cannot have the lock replaces nothing, and an old one is no hindrance",
          "[update]") {
    const TempDir dir;
    const auto exe = dir.path() / "lol";
    const auto lock = dir.path() / ".lol.update.lock";
    test::write_file(exe, "0.1.0", 0755);
    const auto began_with = file_at(exe).value();
    auto staged = StagedBinary::write(dir.path(), "0.2.0").value();
    std::filesystem::create_directory(lock);
    const auto r = staged.commit(exe, began_with);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == Code::io);
    CHECK(test::read_file(exe) == "0.1.0");
    std::filesystem::remove(lock);
    test::write_file(lock, "", 0600); // of an update that was killed
    REQUIRE(staged.commit(exe, began_with).has_value());
    CHECK(test::read_file(exe) == "0.2.0");
    CHECK(test::listing(dir.path()) == std::vector<std::string>{"lol"});
}

TEST_CASE("an update does not bring back a lol that was removed meanwhile", "[update]") {
    Fixture f;
    newer().publish(f.http, f.signer);
    auto options = f.options();
    options.say = [&](std::string_view) { std::filesystem::remove(f.exe); };
    const auto r = self_update(options, f.http);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == Code::io);
    CHECK(test::listing(f.dir).empty());
}

TEST_CASE("update leaves another update's file alone", "[update]") {
    Fixture f;
    newer().publish(f.http, f.signer);
    const auto other = std::format(".lol.update.{}", ::getppid()); // alive as long as we are
    test::write_file(f.dir / other, "half of it", 0600);
    REQUIRE(self_update(f.options(), f.http).has_value());
    CHECK(test::listing(f.dir) == std::vector<std::string>{other, "lol"});
}

TEST_CASE("update's smoke test hands the new binary no environment and ends all it started",
          "[update]") {
    const TempDir tmp;
    const auto binary = tmp.path() / "lol";
    SECTION("no environment") {
        REQUIRE(::setenv("LOL_TEST_KEY", "secret", 1) == 0); // NOLINT(concurrency-mt-unsafe)
        test::write_file(binary, "#!/bin/sh\necho \"lol ${LOL_TEST_KEY:-0.2.0}\"\n", 0755);
        const auto r = smoke_test(binary, "0.2.0", std::chrono::milliseconds{5000});
        ::unsetenv("LOL_TEST_KEY"); // NOLINT(concurrency-mt-unsafe)
        INFO((r ? std::string{} : r.error().message));
        CHECK(r.has_value());
    }
    SECTION("its children") {
        const auto pid_file = tmp.path() / "child";
        const bool hangs = GENERATE(true, false);
        INFO((hangs ? "it hangs" : "it passes and leaves one behind"));
        test::write_file(binary,
                         std::format("#!/bin/sh\nsleep 30 >/dev/null &\necho $! > '{}'\n{}\n",
                                     pid_file.string(),
                                     hangs ? "wait" : "echo 'lol 0.2.0'"),
                         0755);
        const auto limit = std::chrono::milliseconds{hangs ? 500 : 5000};
        CHECK(smoke_test(binary, "0.2.0", limit).has_value() != hangs);
        const auto child = static_cast<pid_t>(std::stol(test::read_file(pid_file)));
        const auto gone = [child] { return ::kill(child, 0) != 0; };
        for (int tries = 0; tries < 250 && !gone(); ++tries) { // whoever adopts it reaps it
            std::this_thread::sleep_for(std::chrono::milliseconds{20});
        }
        CHECK(gone());
    }
}

TEST_CASE("update --pre considers pre-releases", "[update]") {
    Fixture f;
    const FakeRelease rc{
        .version = "0.2.0-rc.1", .binary = test::fake_binary("0.2.0-rc.1"), .prerelease = true};
    rc.publish(f.http, f.signer);
    // /releases (the list) carries the rc; /releases/latest (stable only) still says 0.1.0.
    f.http.serve(
        std::format("{}/releases?per_page=30", test::kApi),
        "[" + f.http.get(std::format("{}/releases/latest", test::kApi), 1U << 20U).value() + "]");
    FakeRelease{.version = std::string{kOld}, .binary = std::string{kOldBinary}}.publish(f.http,
                                                                                         f.signer);

    REQUIRE(std::holds_alternative<UpToDate>(self_update(f.options(), f.http).value()));
    auto options = f.options();
    options.pre = true;
    const auto r = self_update(options, f.http);
    REQUIRE(r.has_value());
    CHECK(std::get<Updated>(*r).to == "0.2.0-rc.1");
    CHECK(test::read_file(f.exe) == rc.binary);
}

TEST_CASE("update is not blocked by a stage file that carries its own pid", "[update]") {
    Fixture f;
    const auto release = newer();
    release.publish(f.http, f.signer);
    // An earlier lol with this pid (a container, where lol is often the same low pid) was killed
    // mid-update: the name is ours now, and nobody else can be writing it.
    test::write_file(f.dir / std::format(".lol.update.{}", ::getpid()), "junk", 0600);
    const auto r = self_update(f.options(), f.http);
    INFO((r ? std::string{} : r.error().message));
    REQUIRE(r.has_value());
    CHECK(test::read_file(f.exe) == release.binary);
    CHECK(test::listing(f.dir) == std::vector<std::string>{"lol"});
}
