#include "lol/update/self_update.hpp"

#include "support/update_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace lol::update;
using namespace std::chrono_literals;

namespace {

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

TEST_CASE("banner line and env opt-out", "[update]") {
    CHECK(banner_line("0.4.0") == "lol 0.4.0 available · lol update");
    CHECK(!passive_check_disabled(nullptr));
    CHECK(!passive_check_disabled(""));
    CHECK(!passive_check_disabled("0"));
    CHECK(passive_check_disabled("1"));
    CHECK(passive_check_disabled("yes"));
}
