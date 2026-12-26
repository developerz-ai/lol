#include "lol/update/self_update.hpp"

#include "support/update_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::update;
using namespace std::chrono_literals;

namespace {

constexpr const char* kExe = "/opt/lol/lol";

struct Fixture {
    test::TestSigner signer;
    test::FakeHttp http;
    test::MemoryKv kv;
    std::chrono::system_clock::time_point now{
        std::chrono::sys_days{std::chrono::year{2026} / 12 / 14}};

    [[nodiscard]] PassiveOptions options(std::string_view current = "0.1.0") const {
        return PassiveOptions{
            .current_version = current, .now = now, .api = test::kApi, .interval = 24h};
    }
};

// A kv whose reads fail, like a locked or corrupt lol.db.
class BrokenKv final : public Kv {
public:
    [[nodiscard]] std::expected<std::optional<std::string>, Error>
    get(std::string_view /*key*/) override {
        return std::unexpected(Error{.code = Code::io, .message = "database is locked", .fix = {}});
    }

    [[nodiscard]] std::expected<void, Error> set(std::string_view /*key*/,
                                                 std::string_view /*value*/) override {
        return std::unexpected(Error{.code = Code::io, .message = "database is locked", .fix = {}});
    }

    [[nodiscard]] std::expected<bool, Error>
    replace_if(std::string_view /*key*/,
               const std::optional<std::string>& /*expected*/,
               std::string_view /*value*/) override {
        return std::unexpected(Error{.code = Code::io, .message = "database is locked", .fix = {}});
    }
};

} // namespace

TEST_CASE("passive check surfaces kv and network failures", "[update]") {
    Fixture f;
    BrokenKv broken;
    CHECK(passive_check(f.options(), broken, f.http).error().code == Code::io);
    CHECK(passive_check(f.options(), f.kv, f.http).error().code == Code::network);
    CHECK(f.kv.values().empty()); // a failed check is retried next start, not cached
}

TEST_CASE("passive check asks the API at most once per day", "[update]") {
    Fixture f;
    test::FakeRelease{.version = "0.4.0", .binary = "x"}.publish(f.http, f.signer);

    CHECK(passive_check(f.options(), f.kv, f.http).value() == "0.4.0");
    CHECK(f.http.requests().size() == 1);
    CHECK(f.kv.values().at(std::string{kLatestKey}) == "0.4.0");

    f.now += 23h;
    CHECK(passive_check(f.options(), f.kv, f.http).value() == "0.4.0");
    CHECK(f.http.requests().size() == 1);

    // After updating to 0.4.0 the cached answer no longer shows a banner.
    CHECK(passive_check(f.options("0.4.0"), f.kv, f.http).value() == std::nullopt);

    f.now += 2h;
    CHECK(passive_check(f.options(), f.kv, f.http).value() == "0.4.0");
    CHECK(f.http.requests().size() == 2);
}

TEST_CASE("passive check re-checks after an unreadable or future stamp", "[update]") {
    Fixture f;
    test::FakeRelease{.version = "0.1.0", .binary = "x"}.publish(f.http, f.signer);
    REQUIRE(f.kv.set(kCheckedAtKey, "garbage"));
    CHECK(passive_check(f.options(), f.kv, f.http).value() == std::nullopt);
    CHECK(f.http.requests().size() == 1);

    f.now -= 48h; // clock moved back: the stored stamp is in the future
    CHECK(passive_check(f.options(), f.kv, f.http).value() == std::nullopt);
    CHECK(f.http.requests().size() == 2);
}

TEST_CASE("what lol installs by itself: a release's own binary, within its major version",
          "[update]") {
    const test::TempDir tmp;
    const auto exe = tmp.path() / "lol";
    CHECK_FALSE(installs_itself("1.11.0-dev", "1.12.0", exe)); // built by hand
    CHECK_FALSE(installs_itself("1.12.0-rc.1", "1.12.0", exe));
    CHECK_FALSE(installs_itself("0.0.0-ci.7", "0.1.0", exe));
    CHECK_FALSE(installs_itself("dev", "1.12.0", exe));
    CHECK_FALSE(installs_itself("1.11.0", "2.0.0", exe)); // may break something (decision 014)
    CHECK_FALSE(installs_itself("1.11.0", "1.12.0", "/usr/bin/lol"));
    CHECK_FALSE(installs_itself("1.11.0", "1.12.0", tmp.path() / "gone" / "lol"));
    CHECK_FALSE(installs_itself("1.11.0", "1.12.0", {})); // nobody knows where lol is
    CHECK(installs_itself("1.11.0", "1.12.0", exe));
}

TEST_CASE("one try a day at installing a version, whatever came of it", "[update]") {
    Fixture f;
    BrokenKv broken;
    const auto tries = [&f](std::string_view version) {
        return take_try(f.options(), version, kExe, f.kv).value().has_value();
    };
    // A try that cannot be noted would be made again at every start.
    CHECK(take_try(f.options(), "0.4.0", kExe, broken).error().code == Code::io);

    CHECK(tries("0.4.0"));
    CHECK_FALSE(tries("0.4.0"));
    f.now += 23h;
    CHECK_FALSE(tries("0.4.0"));
    CHECK(tries("0.4.10")); // another one
    CHECK_FALSE(tries("0.4.10"));
    f.now += 25h;
    CHECK(tries("0.4.10"));

    f.now -= 48h; // the clock went back: the stamp is in the future
    CHECK(tries("0.4.10"));
    for (const auto* unreadable : {"garbage", "0.4.10", "0.4.10 ", "0.4.10 soon", ""}) {
        INFO(unreadable);
        REQUIRE(f.kv.set(tried_key(kExe), unreadable));
        CHECK(tries("0.4.10"));
    }
}

TEST_CASE("two copies of lol under one HOME have a try each", "[update]") {
    Fixture f;
    CHECK(take_try(f.options(), "0.4.0", kExe, f.kv).value());
    CHECK(take_try(f.options(), "0.4.0", "/opt/other/lol", f.kv).value());
    CHECK_FALSE(take_try(f.options(), "0.4.0", kExe, f.kv).value());
    CHECK_FALSE(take_try(f.options(), "0.4.0", "/opt/other/lol", f.kv).value());
}

TEST_CASE("two lols that start together take one try", "[update]") {
    Fixture f;
    Try theirs;
    // Between this one's look at the last try and its claim.
    f.kv.meanwhile([&] { theirs = take_try(f.options(), "0.4.0", kExe, f.kv).value().value(); });
    CHECK_FALSE(take_try(f.options(), "0.4.0", kExe, f.kv).value());
    CHECK(theirs.key == tried_key(kExe));
    CHECK(f.kv.values().at(tried_key(kExe)) == theirs.claim);
}

TEST_CASE("a try is given back by the lol that took it, and only its own", "[update]") {
    Fixture f;
    const auto taken = [&f](std::string_view version) {
        return take_try(f.options(), version, kExe, f.kv).value().value();
    };
    REQUIRE(give_back_try(taken("0.4.0"), f.kv));
    const auto mine = taken("0.4.0"); // so there is one again

    // Another lol found a later release meanwhile, and is at it.
    const auto theirs = taken("0.4.1");
    REQUIRE(give_back_try(mine, f.kv));
    CHECK_FALSE(take_try(f.options(), "0.4.1", kExe, f.kv).value());

    BrokenKv broken;
    CHECK(give_back_try(theirs, broken).error().code == Code::io);
}

TEST_CASE("banner line and env opt-out", "[update]") {
    CHECK(banner_line("0.4.0") == "lol 0.4.0 available · lol update");
    CHECK(installed_line("0.4.0") == "lol 0.4.0 installed · the next start has it");
    CHECK(!passive_check_disabled(nullptr));
    CHECK(!passive_check_disabled(""));
    CHECK(!passive_check_disabled("0"));
    CHECK(passive_check_disabled("1"));
    CHECK(passive_check_disabled("yes"));
}
