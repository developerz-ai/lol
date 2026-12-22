// `batch` through the real binary (contracts § 3): one call that reads, searches and runs a command
// comes back as one result in one turn, and a guard still refuses what it refuses alone.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::e2e;

namespace {

constexpr std::string_view kMine = "# the user's half-done work\n";

Say report(std::string_view first) {
    return Say{std::format(
        "{}\nChanged: nothing.\nVerified: nothing to run.\nDeferred: nothing.\nNext: nothing.",
        first)};
}

struct Rig {
    ScriptedModel model;
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;

    Captured run(std::vector<std::string> args) const {
        auto result = world.run(repo.root(), std::move(args));
        if (!result) {
            FAIL(result.error());
        }
        return std::move(*result);
    }

    [[nodiscard]] std::string result_of(std::string_view call) const {
        const auto sent = sent_tool_result(provider->requests(), call);
        return sent ? sent->text : std::string{"<no result was sent>"};
    }

    // Requests of the main agent: neither the judge nor a pulse.
    [[nodiscard]] std::size_t main_requests() const {
        std::size_t n = 0;
        for (const auto& r : provider->requests()) {
            n += r.method == "POST" && !r.body.contains("You are the judge") &&
                 !r.body.contains("pulse");
        }
        return n;
    }
};

Rig rig(std::vector<ScriptedModel::Turn> turns) {
    ScriptedModel model{"claude-e2e-1"};
    model.main(std::move(turns));
    model.judge({ScriptedModel::met()});
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const auto url = (*provider)->base_url();
    return Rig{.model = std::move(model),
               .provider = std::move(*provider),
               .repo = std::move(*repo),
               .world = LolWorld{url}};
}

} // namespace

TEST_CASE("e2e: one batch reads, greps and runs a command, all back in one turn", "[e2e]") {
    const Rig r =
        rig({{Call{.id = "b1",
                   .name = "batch",
                   .input_json = R"({"calls":[{"tool":"read","args":{"path":"calc.sh"}},)"
                                 R"({"tool":"grep","args":{"pattern":"echo"}},)"
                                 R"({"tool":"bash","args":{"command":"echo from-bash"}}]})"}},
             {report("calc.sh echoes a sum.")}});

    const auto ran = r.run({"-p", "What does calc.sh do?"});
    INFO(show(ran));
    INFO(r.model.misses_text());
    CHECK(ran.exit.code == 0);
    const auto answer = r.result_of("b1");
    INFO(answer);
    CHECK(answer.starts_with("[1 read]\n1: "));
    CHECK(answer.contains("\n\n[2 grep]\n"));
    CHECK(answer.contains("calc.sh\n4:"));
    CHECK(answer.contains("\n\n[3 bash]\nexit=0"));
    CHECK(answer.contains("from-bash"));
    CHECK(r.main_requests() == 2); // the batch's turn and the report: no round trip per call
}

TEST_CASE("e2e: a guard inside a batch refuses as it does alone, and the rest still runs",
          "[e2e]") {
    const Rig r =
        rig({{Call{.id = "b1",
                   .name = "batch",
                   .input_json =
                       R"({"calls":[{"tool":"bash","args":{"command":"git restore calc.sh"}},)"
                       R"({"tool":"read","args":{"path":"calc.sh"}}]})"}},
             {report("Left it.")}});
    std::ofstream(r.repo.root() / "calc.sh", std::ios::binary) << kMine;

    const auto ran = r.run({"-p", "What does calc.sh do?"});
    INFO(show(ran));
    INFO(r.model.misses_text());
    CHECK(ran.exit.code == 0);
    CHECK(r.repo.read("calc.sh").value_or("<gone>") == kMine);
    const auto answer = r.result_of("b1");
    INFO(answer);
    CHECK(answer.starts_with("[1 bash · error]\n"));
    CHECK(answer.contains("the user's uncommitted"));
    CHECK(answer.contains("[2 read]\n1: # the user's half-done work"));
}
