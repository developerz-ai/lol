#include "lol/app/log.hpp"
#include "lol/config/scrub.hpp"

#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace log = lol::app::log;
using lol::config::Scrubber;

namespace {

// The whole log after the process-wide logger has flushed and stopped.
std::string closed_log(const lol::test::TempDir& dir) {
    log::close();
    std::ifstream in(dir / "lol.log", std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

} // namespace

TEST_CASE("log: the first session's key stays redacted after a second one opened it", "[app]") {
    const lol::test::TempDir dir;
    REQUIRE(log::open(dir.path(), Scrubber{std::vector<std::string>{"first-secret"}}));
    REQUIRE(log::open(dir.path(), Scrubber{std::vector<std::string>{"second-secret"}}));
    log::info("keys first-secret and second-secret");
    const auto text = closed_log(dir);
    CHECK(text.contains("keys «redacted» and «redacted»"));
    CHECK_FALSE(text.contains("secret"));
}

TEST_CASE("log: keys of two sessions that overlap are redacted whole", "[app]") {
    const lol::test::TempDir dir;
    REQUIRE(log::open(dir.path(), Scrubber{std::vector<std::string>{"abcdefgh"}}));
    REQUIRE(log::open(dir.path(), Scrubber{std::vector<std::string>{"abcdefgh-the-longer-key"}}));
    log::info("[abcdefgh-the-longer-key] [abcdefgh] [plain]");
    CHECK(closed_log(dir).contains("[«redacted»] [«redacted»] [plain]"));
}
