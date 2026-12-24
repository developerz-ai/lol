#include "lol/update/semver.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string_view>

using lol::update::compare;
using lol::update::parse_semver;
using lol::update::SemVer;

namespace {

SemVer must_parse(std::string_view text) {
    auto parsed = parse_semver(text);
    REQUIRE(parsed.has_value());
    return parsed.value_or(SemVer{});
}

bool less(std::string_view a, std::string_view b) {
    return std::is_lt(compare(must_parse(a), must_parse(b)));
}

} // namespace

TEST_CASE("semver rejects what is not a version", "[update]") {
    for (const auto* bad : {"",
                            "v",
                            "1",
                            "1.2",
                            "1.2.3.4",
                            "01.2.3",
                            "1.2.x",
                            "1.2.3-",
                            "1.2.3-a..b",
                            "1.2.3-a_b",
                            "-1.2.3",
                            "1.2.3 "}) {
        INFO(bad);
        CHECK(!parse_semver(bad).has_value());
    }
}

TEST_CASE("semver parses tags and build metadata", "[update]") {
    const auto v = must_parse("v0.12.3-rc.1+abc");
    CHECK(v.major == 0);
    CHECK(v.minor == 12);
    CHECK(v.patch == 3);
    CHECK(v.pre == "rc.1");
    CHECK(v.str() == "0.12.3-rc.1");
    CHECK(must_parse("1.0.0").str() == "1.0.0");
}

TEST_CASE("semver precedence follows semver 2.0.0", "[update]") {
    // The spec's own example chain.
    constexpr std::array<std::string_view, 11> kChain{"1.0.0-alpha",
                                                      "1.0.0-alpha.1",
                                                      "1.0.0-alpha.beta",
                                                      "1.0.0-beta",
                                                      "1.0.0-beta.2",
                                                      "1.0.0-beta.11",
                                                      "1.0.0-rc.1",
                                                      "1.0.0",
                                                      "1.0.1",
                                                      "1.1.0",
                                                      "2.0.0"};
    for (std::size_t i = 0; i + 1 < kChain.size(); ++i) {
        const auto lower = kChain.at(i);
        const auto upper = kChain.at(i + 1);
        INFO(lower << " < " << upper);
        CHECK(less(lower, upper));
        CHECK(!less(upper, lower));
    }
    CHECK(std::is_eq(compare(must_parse("v1.2.3"), must_parse("1.2.3+build"))));
    CHECK(less("0.1.0-dev", "0.1.0"));
    CHECK(less("0.9.0", "0.10.0"));
}
