#include "lol/app/pulser.hpp"

#include "support/agent_fakes.hpp"

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <future>
#include <string>
#include <thread>
#include <vector>

using namespace lol;
using namespace lol::app;
using namespace std::chrono_literals;

namespace {

struct Rig {
    boost::asio::io_context io;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work{
        io.get_executor()};
    agent::test::FakeProvider model;
    std::promise<std::expected<Pulser::Written, std::string>> written;
    std::atomic<int> calls{0};
    Pulser pulser{io.get_executor(), model, "s3cr3t", [this](auto w) {
                      ++calls;
                      written.set_value(std::move(w));
                  }};
    std::jthread thread{[this] { io.run(); }};

    Rig() = default;
    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;
    Rig(Rig&&) = delete;
    Rig& operator=(Rig&&) = delete;

    ~Rig() {
        pulser.cancel();
        work.reset();
        io.stop();
    }

    auto result() {
        auto f = written.get_future();
        REQUIRE(f.wait_for(30s) == std::future_status::ready);
        return f.get();
    }
};

provider::Message says(std::string text) {
    provider::Message m;
    m.role = provider::Role::assistant;
    m.parts.emplace_back(provider::Text{std::move(text)});
    m.stop = provider::StopReason::end_turn;
    return m;
}

} // namespace

TEST_CASE("app pulser: a reply that is no pulse is an error, not a made-up one", "[app]") {
    Rig r;
    r.model.push(says("all good!"));
    REQUIRE(r.pulser.start("p/m", {}, std::nullopt));
    const auto w = r.result();
    REQUIRE_FALSE(w);
    CHECK(w.error().contains("missing"));
}

TEST_CASE("app pulser: one at a time; a dropped one reports nothing", "[app][concurrency]") {
    Rig r;
    r.model.push_hang();
    REQUIRE(r.pulser.start("p/m", {}, std::nullopt));
    CHECK_FALSE(r.pulser.start("p/m", {}, std::nullopt));
    r.pulser.cancel();
    CHECK(r.calls == 0);
    r.model.push(says("done a\nnow b\nnext c\nETA ~10 min (±2)"));
    REQUIRE(r.pulser.start("p/m", {}, std::nullopt)); // the next one is free to go
    CHECK(r.result().has_value());
}

TEST_CASE("app pulser: the pulse is written from the state, its ETA within the pace", "[app]") {
    Rig r;
    r.model.push(says("done a\nnow b\nnext c\nETA ~100 min (±5)"));
    ui::PulseSnapshot state;
    state.goal = "GOAL-TEXT";
    REQUIRE(r.pulser.start("p/m", state, 10min));
    const auto w = r.result();
    REQUIRE(w);
    CHECK(w->pulse.eta == 20min);
    CHECK(w->state.goal == "GOAL-TEXT");
}

TEST_CASE("app pulser: what is done is told once an item is ticked off, not before", "[app]") {
    const auto done_with = [](ui::PulseSnapshot state) {
        Rig r;
        r.model.push(says("done nothing finished yet\nnow b\nnext c\nETA ?"));
        const bool started = r.pulser.start("p/m", std::move(state), std::nullopt);
        REQUIRE(started);
        const auto w = r.result();
        REQUIRE(w);
        return w->pulse.done;
    };
    CHECK(done_with({}).empty()); // it may be committed and pushed, and nobody ticked it off
    ui::PulseSnapshot ticked;
    ticked.finished = {{"a", 10min}};
    const auto told = done_with(std::move(ticked));
    CHECK_FALSE(told.empty());
}

TEST_CASE("app pulser: the pulse is a one-shot call under the session's key, agent pulse",
          "[app]") {
    Rig r;
    r.model.push(says("done a\nnow b\nnext c\nETA ~10 min (±2)"));
    REQUIRE(r.pulser.start("p/m", {}, std::nullopt));
    REQUIRE(r.result().has_value());
    const auto sent = r.model.requests();
    REQUIRE(sent.size() == 1);
    CHECK(sent[0].agent == "pulse");
    CHECK(sent[0].session_secret == "s3cr3t");
    CHECK_FALSE(sent[0].cache); // nothing reads a cache written for one pulse
}

TEST_CASE("app pulser: a model that thinks its tokens away is asked twice, not all run long",
          "[app]") {
    boost::asio::io_context io;
    agent::test::FakeProvider model;
    std::vector<bool> written;
    Pulser pulser{
        io.get_executor(), model, "s3cr3t", [&](auto w) { written.push_back(w.has_value()); }};
    const auto pulse = [&](provider::Message reply) {
        model.push(std::move(reply));
        REQUIRE(pulser.start("p/m", {}, std::nullopt));
        io.restart();
        io.run();
    };
    auto cut = says("");
    cut.stop = provider::StopReason::max_tokens;
    pulse(cut);
    CHECK_FALSE(pulser.hopeless());
    pulse(cut);
    CHECK(pulser.hopeless());
    pulse(says("done a\nnow b\nnext c\nETA ~10 min (±2)")); // asked for by hand
    CHECK_FALSE(pulser.hopeless());
    CHECK(written == std::vector{false, false, true});
    // Nothing to think about: off, and by choice, so that no default turns it on.
    CHECK(model.requests().front().reasoning == provider::Reasoning::off);
    CHECK(model.requests().front().reasoning_chosen);
}
