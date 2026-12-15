// GCC 13-16 under -O2 -fsanitize=thread report two false positives in Asio code inlined into
// these tests: -Wnull-dereference in io_context/strand executor comparison, and
// -Wmismatched-new-delete on every awaitable frame (GCC PR 109224), at whichever test coroutine
// the inliner picks. Test code only; the production sources scope theirs per function.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wnull-dereference"
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
#include "lol/agent/staff.hpp"

#include "support/agent_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;

// "glm 5.4" → z-ai/glm-5.4; anything with "nope" is unknown.
class FakeResolver final : public ModelResolver {
public:
    std::expected<std::string, std::string> resolve(std::string_view ref) const override {
        if (ref.find("nope") != std::string_view::npos) {
            return std::unexpected(std::format("no model matches \"{}\"", ref));
        }
        std::string id(ref);
        std::ranges::replace(id, ' ', '-');
        return "z-ai/" + id;
    }

    bool mentions_model(std::string_view text) const override {
        return text.find("glm") != std::string_view::npos;
    }
};

struct Board {
    FakeResolver resolver;
    std::vector<Staff> persisted;
    StaffBoard board{
        Staff{"opus", {"opus"}, "air", "glm", "air"}, resolver, [this](const Staff& s) {
            persisted.push_back(s);
            return std::expected<void, std::string>{};
        }};
};

} // namespace

TEST_CASE("staff: unknown refs, roles and scopes are errors, nothing changes", "[agent][staff]") {
    Board b;
    auto bad_ref =
        b.board.apply(boost::json::object{{"roles", {{"worker", boost::json::array{"nope 1"}}}}});
    REQUIRE_FALSE(bad_ref);
    CHECK(bad_ref.error() == "no model matches \"nope 1\"");
    CHECK_FALSE(b.board.apply(boost::json::object{{"roles", {{"pilot", "glm"}}}}));
    CHECK_FALSE(b.board.apply(boost::json::object{{"scope", "forever"}}));
    CHECK_FALSE(b.board.apply(boost::json::object{{"roles", {{"worker", "glm"}}}})); // not a list
    CHECK(b.board.current().worker == std::vector<std::string>{"opus"});
}

TEST_CASE("staff: \"using X\" changes workers for this command only", "[agent][staff]") {
    Board b;
    auto r =
        b.board.apply(boost::json::object{{"roles", {{"worker", boost::json::array{"glm 5.4"}}}}});
    REQUIRE(r);
    CHECK(r->find("staff (command): main opus, worker z-ai/glm-5.4") != std::string::npos);
    CHECK(r->find("Resolved: glm 5.4 → z-ai/glm-5.4") != std::string::npos);
    CHECK(b.board.current().main == "opus");
    CHECK(b.board.current().line() == "opus + glm-5.4");
    b.board.end_command();
    CHECK(b.board.current().worker == std::vector<std::string>{"opus"});
}

TEST_CASE("staff: \"just X\" sets every role; persist writes it", "[agent][staff]") {
    Board b;
    REQUIRE(b.board.apply(boost::json::object{{"only", "kimi k3"}, {"scope", "persist"}}));
    auto s = b.board.current();
    CHECK(s.main == "z-ai/kimi-k3");
    CHECK(s.judge == "z-ai/kimi-k3");
    REQUIRE(b.persisted.size() == 1);
    b.board.end_command();
    CHECK(b.board.current().explore == "z-ai/kimi-k3"); // persisted, not command-scoped
}

TEST_CASE("staff: a failing persist is reported", "[agent][staff]") {
    FakeResolver resolver;
    StaffBoard board(Staff{"m", {"m"}, "m", "m", "m"}, resolver, [](const Staff&) {
        return std::expected<void, std::string>(std::unexpected("disk full"));
    });
    auto r = board.apply(boost::json::object{{"only", "x"}, {"scope", "persist"}});
    REQUIRE_FALSE(r);
    CHECK(r.error() == "could not persist the staff: disk full");
    CHECK(board.current().main == "m");
}

TEST_CASE("staff: workers rotate across parallel tasks", "[agent][staff]") {
    Board b;
    REQUIRE(b.board.apply(
        boost::json::object{{"roles", {{"worker", boost::json::array{"kimi", "glm"}}}}}));
    CHECK(b.board.models_for("worker") == std::vector<std::string>{"z-ai/kimi", "z-ai/glm"});
    CHECK(b.board.models_for("worker") == std::vector<std::string>{"z-ai/glm", "z-ai/kimi"});
    CHECK(b.board.models_for("explore") == std::vector<std::string>{"air"});
    CHECK(b.board.models_for("review") == std::vector<std::string>{"glm"});
}

TEST_CASE("auto staff: cheap explore, other-family judge, same profile only", "[agent][staff]") {
    CatalogModel main{"opus", "claude", "work", 15.0, true, 1'000'000};
    std::vector<CatalogModel> cat{
        main,
        {"sonnet", "claude", "work", 3.0, true, 1'000'000},
        {"glm-air", "glm", "work", 0.2, true, 128'000},
        {"glm-5.4", "glm", "work", 1.0, true, 200'000},
        {"tiny", "glm", "work", 0.01, true, 32'000},     // window too small
        {"notools", "x", "work", 0.001, false, 200'000}, // no tool calling
        {"cheap-personal", "qwen", "home", 0.001, true, 200'000},
    };
    auto s = auto_staff(main, cat);
    CHECK(s.main == "opus");
    CHECK(s.worker == std::vector<std::string>{"opus"});
    CHECK(s.explore == "glm-air");
    CHECK(s.compact == "glm-air");
    CHECK(s.judge == "glm-5.4");
    auto alone = auto_staff(main, std::vector<CatalogModel>{main});
    CHECK(alone.judge == "opus");
    CHECK(alone.explore == "opus");
}

TEST_CASE("staff: the set_models tool answers errors as tool errors", "[agent][staff]") {
    Board b;
    auto tool = b.board.tool();
    CHECK(tool.def.name == "set_models");
    auto out = run_co(
        [](LocalTool& t) -> asio::awaitable<CallOutcome> {
            co_return co_await t.run(call("1", "set_models", {{"only", "nope"}}),
                                     CallContext{"main", {}});
        },
        tool);
    CHECK(out.result.is_error);
    CHECK(b.resolver.mentions_model("using glm for workers"));
}

TEST_CASE("staff: a persisted change never carries a command-scoped override with it",
          "[agent][staff]") {
    Board b;
    REQUIRE(
        b.board.apply(boost::json::object{{"roles", {{"worker", boost::json::array{"glm 5.4"}}}}}));
    REQUIRE(
        b.board.apply(boost::json::object{{"roles", {{"judge", "kimi"}}}, {"scope", "persist"}}));
    REQUIRE(b.persisted.size() == 1);
    CHECK(b.persisted[0].worker == std::vector<std::string>{"opus"});
    CHECK(b.persisted[0].judge == "z-ai/kimi");
    b.board.end_command();
    CHECK(b.board.current().worker == std::vector<std::string>{"opus"});
    CHECK(b.board.current().judge == "z-ai/kimi");
}

TEST_CASE("staff: a command-scoped main change says the main agent did not switch",
          "[agent][staff]") {
    Board b;
    auto r = b.board.apply(boost::json::object{{"roles", {{"main", "kimi"}}}});
    REQUIRE(r);
    CHECK(r->contains("staff (command): main opus"));
    CHECK(r->contains("NOT switched while this command runs: the main agent stays on opus"));
    CHECK(r->contains("/model <ref>"));
    CHECK(b.board.current().main == "opus");

    auto only = b.board.apply(boost::json::object{{"only", "kimi"}});
    REQUIRE(only);
    CHECK(only->contains("this command's judge stays on glm, the compactor stays on air"));
    CHECK(b.board.current().worker == std::vector<std::string>{"z-ai/kimi"});
    CHECK(b.board.base().main == "opus");
}

TEST_CASE("staff: a session-scoped main change says it starts with the next message",
          "[agent][staff]") {
    Board b;
    auto r =
        b.board.apply(boost::json::object{{"roles", {{"main", "kimi"}}}, {"scope", "session"}});
    REQUIRE(r);
    CHECK(r->contains("the main agent stays on opus. Tell the user: the change applies from"));
    CHECK(b.board.base().main == "z-ai/kimi");

    b.board.begin_command(b.board.base()); // the next command took it over
    auto again = b.board.apply(boost::json::object{{"roles", {{"explore", "kimi"}}}});
    REQUIRE(again);
    CHECK_FALSE(again->contains("NOT switched"));
    auto saved =
        b.board.apply(boost::json::object{{"roles", {{"explore", "glm"}}}, {"scope", "persist"}});
    REQUIRE(saved);
    CHECK(saved->contains("Saved for later sessions: the main model only"));
}
