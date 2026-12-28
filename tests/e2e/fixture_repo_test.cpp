// The harness's own contract: the tests' PATH has what the machine's has, less what would leave a
// trace of the tests on it.
#include "support/fixture_repo.hpp"
#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <ranges>
#include <string>
#include <string_view>

using namespace lol::e2e;

TEST_CASE("e2e support: a git beside a ulsp stays on the tests' PATH", "[e2e]") {
    const TempDir machine{"machine"};
    const TempDir links{"links"};
    const auto dir = [&machine](std::string_view name,
                                std::initializer_list<const char*> programs) {
        const auto out = machine.path() / name;
        std::filesystem::create_directory(out);
        for (const auto* program : programs) {
            std::ofstream(out / program) << "#!/bin/sh\necho " << program << '\n';
            std::filesystem::permissions(out / program, std::filesystem::perms::owner_all);
        }
        return out.string();
    };
    const auto brew = dir("brew", {"git", "ulsp"});
    const auto own = dir("own", {"heavy", "rg"});
    const auto plain = dir("plain", {"sh"});

    const auto path = without_hidden(std::format("{}:{}:{}", brew, own, plain), links.path());
    CHECK(path.ends_with(":" + plain)); // as it is
    const auto found = [&path](std::string_view program) {
        for (const auto part : std::views::split(path, ':')) {
            if (std::filesystem::exists(std::filesystem::path{std::string_view{part}} / program)) {
                return true;
            }
        }
        return false;
    };
    CHECK(found("git"));
    CHECK(found("rg"));
    CHECK_FALSE(found("ulsp"));
    CHECK_FALSE(found("heavy"));
}
