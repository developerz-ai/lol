// The questions on the REPL's screen: which line typed meanwhile answers one.
#include "lol/app/picks_screen.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <exception>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol;
using namespace lol::app;

TEST_CASE("app: a typed line answers a pick only while that one is on the screen", "[app]") {
    boost::asio::io_context io;
    PicksScreen picks{{.clean = [](std::string_view text) { return std::string{text}; },
                       .changed = [] {},
                       .decided = [](const std::vector<agent::Decision>&) {}}};
    std::vector<agent::Decision> got;
    boost::asio::co_spawn(
        io,
        picks.ask({{.text = "Name?", .options = {"shop", "store"}, .why = ""}}, /*waits=*/true),
        [&got](const std::exception_ptr& failed, std::vector<agent::Decision> decisions) {
            CHECK_FALSE(failed);
            got = std::move(decisions);
        });
    io.poll();
    REQUIRE(picks.waiting() == 1);
    CHECK_FALSE(picks.answer("bazaar")); // nothing is drawn yet
    CHECK(picks.render(80, 0, {}).empty());
    CHECK_FALSE(picks.answer("bazaar")); // nor is there a row for it
    SECTION("drawn") {
        CHECK(picks.render(80, 2, {}).size() == 2);
        CHECK(picks.answer("bazaar"));
    }
    SECTION("sent from elsewhere, where it is seen whatever this window holds") {
        CHECK(picks.answer("bazaar", /*elsewhere=*/true));
    }
    io.restart();
    io.run();
    REQUIRE(got.size() == 1);
    CHECK(got[0].answer == "bazaar");
    CHECK(got[0].by_user);
}
