// Two lols in one checkout: each is told of the other, so that neither commits the other's files or
// switches the branch under it. Seen on v1.1.0: the first one's commit held the second's work.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr std::string_view kToTheLater = "Another lol is at work in this checkout";
constexpr std::string_view kToTheEarlier = "Another lol began to work in this checkout";

ScriptedModel waits_at(const Gate& gate) {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("ANSWERED")}}});
    model.judge({ScriptedModel::met()});
    return model;
}

std::vector<std::string> posts(const FakeProvider& provider) {
    std::vector<std::string> out;
    for (const auto& r : provider.requests()) {
        if (r.method == "POST") {
            out.push_back(r.body);
        }
    }
    return out;
}

} // namespace

TEST_CASE("e2e: two lols at work in one checkout are told of each other", "[e2e]") {
    const bool plain = GENERATE(false, true); // the first one at a plain line, or at a goal
    CAPTURE(plain);
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const Gate one{repo->root(), "one"};
    const Gate two{repo->root(), "two"};
    const auto first_model = waits_at(one);
    const auto second_model = waits_at(two);
    auto first = FakeProvider::start(first_model.responder());
    auto second = FakeProvider::start(second_model.responder());
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    LolWorld world{(*first)->base_url()};
    std::filesystem::create_directories(world.home() / ".lol");
    std::ofstream(world.home() / ".lol" / "config.toml")
        << std::format("[one]\nurl = \"{}\"\nkey = \"KEY-ONE-0123456789\"\n"
                       "[two]\nurl = \"{}\"\nkey = \"KEY-TWO-0123456789\"\n",
                       (*first)->base_url(),
                       (*second)->base_url());
    std::vector<std::string> args{"-m", "one/claude-e2e-1", "-p", "GOAL-ALPHA"};
    if (plain) {
        std::erase(args, "-p");
    }
    auto a = world.start(repo->root(), std::move(args), /*pty=*/plain);
    REQUIRE(a.has_value());
    // Drain even before the first FIFO: a full terminal can block startup too.
    {
        const bool reached =
            a->read_until(60s, [&] { return std::filesystem::exists(one.reached()); });
        INFO("first lol reaching its FIFO, provider POSTs: " << posts(**first).size());
        INFO("stdout:\n" << a->out() << "\nstderr:\n" << a->err());
        REQUIRE(reached);
    }
    auto b = world.start(repo->root(), {"-m", "two/claude-e2e-1", "-p", "GOAL-BETA"}, false);
    REQUIRE(b.has_value());
    {
        const bool reached =
            b->read_until(60s, [&] { return std::filesystem::exists(two.reached()); });
        INFO("second lol reaching its FIFO, provider POSTs: " << posts(**second).size());
        INFO("stdout:\n" << b->out() << "\nstderr:\n" << b->err());
        REQUIRE(reached);
    }

    const auto to_b = posts(**second);
    REQUIRE_FALSE(to_b.empty());
    CHECK(to_b.front().contains(kToTheLater));
    CHECK_FALSE(to_b.front().contains("GOAL-ALPHA")); // two providers: that is not for this one
    CHECK_FALSE(posts(**first).front().contains("Another lol")); // it was alone then

    one.open();
    // Read meanwhile: a lol on a terminal nobody reads stands still once that is full.
    {
        const bool sent = a->read_until(60s, [&] { return posts(**first).size() >= 2; });
        INFO("first lol sending its next request, provider POSTs: " << posts(**first).size());
        INFO("stdout:\n" << a->out() << "\nstderr:\n" << a->err());
        REQUIRE(sent);
    }
    if (plain) {
        CHECK(quit(*a).has_value());
    } else {
        CHECK(a->wait(60s).has_value());
    }
    const auto to_a = posts(**first);
    CHECK(to_a[1].contains(kToTheEarlier));
    CHECK_FALSE(to_a[1].contains("GOAL-BETA"));
    two.open();
    CHECK(b->wait(60s).has_value());
    INFO(b->out() << b->err());
    CHECK((b->out() + b->err()).contains("another lol works in this checkout"));
    CHECK((b->out() + b->err()).contains("GOAL-ALPHA")); // the user is told what it works on

    // Both have ended: the next one is alone.
    const auto before = posts(**first).size();
    auto c = world.start(repo->root(), {"-m", "one/claude-e2e-1", "-p", "GOAL-GAMMA"}, false);
    REQUIRE(c.has_value());
    const bool sent = c->read_until(60s, [&] { return posts(**first).size() > before; });
    CAPTURE(before);
    INFO("next lol sending its first request, provider POSTs: " << posts(**first).size());
    INFO("stdout:\n" << c->out() << "\nstderr:\n" << c->err());
    REQUIRE(sent);
    CHECK_FALSE(posts(**first)[before].contains("Another lol"));
}
