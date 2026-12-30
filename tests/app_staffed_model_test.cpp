// What keeps lol's own picks safe: main takes over from one that fails, and what picks dearer
// than main spend is bounded. Models the user named pass through.

#include "lol/agent/failover.hpp"
#include "lol/app/staffed_model.hpp"

#include "support/agent_fakes.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <map>
#include <string>
#include <vector>

using namespace lol;
using namespace lol::agent;
using namespace lol::agent::test;

namespace {

class NoNames final : public ModelResolver {
public:
    std::expected<std::string, std::string> resolve(std::string_view ref) const override {
        return std::string{ref};
    }
};

Pick pick(std::string ref, std::string family, double price) {
    return {.ref = std::move(ref),
            .family = std::move(family),
            .score = {170, 167, 173},
            .price = price};
}

using Prices = std::map<std::string, provider::Pricing, std::less<>>;

// The hub with the router's bills: one for each reply, and for one that was cut off, too.
struct Billed final : Model {
    FakeProvider& hub;
    const Prices& prices;
    std::function<void(const provider::UsageRecord&)> bill{};

    Billed(FakeProvider& h, const Prices& p) : hub(h), prices(p) {}

    asio::awaitable<std::expected<provider::Message, provider::Error>>
    stream(const provider::Request& request, provider::EventSink& sink) override {
        auto reply = co_await hub.stream(request, sink);
        const auto slash = request.model.find('/');
        provider::UsageRecord record{.agent = request.agent,
                                     .provider = request.model.substr(0, slash),
                                     .model = request.model.substr(slash + 1),
                                     .usage = reply ? reply->usage : reply.error().at_most};
        if (const auto it = prices.find(request.model); it != prices.end()) {
            record.ceiling_usd = provider::cost_ceiling(record.usage, it->second);
        }
        bill(record);
        co_return reply;
    }

    asio::awaitable<ModelLimits> limits(std::string ref) override {
        return hub.limits(std::move(ref));
    }
};

// Every reply of the fake hub: 10 tokens out, and a little in.
struct Rig {
    FakeProvider hub;
    NoNames names;
    StaffBoard staff{Staff::all("r/main"), names, [](const Staff&, bool) {
                         return std::expected<void, std::string>{};
                     }};
    Prices prices{{"r/main", {.in = 1, .out = 1, .cache_read = 1}},
                  {"r/cheap", {.in = 0.1, .out = 0.1, .cache_read = 0.1}},
                  {"r/smart", {.in = 0, .out = 50'000, .cache_read = 2}}}; // a reply costs $0.50
    std::vector<std::string> notices;
    Billed billed{hub, prices};
    app::StaffedModel model;

    explicit Rig(app::StaffLimits limits = {})
        : model({.model = billed,
                 .staff = staff,
                 .price = [this](std::string_view ref) -> std::optional<provider::Pricing> {
                     const auto it = prices.find(ref);
                     return it != prices.end() ? std::optional{it->second} : std::nullopt;
                 },
                 .notice = [this](const std::string& n) { notices.push_back(n); }},
                limits) {
        billed.bill = [this](const provider::UsageRecord& r) { model.on_usage(r); };
        staff.offer({.main = pick("r/main", "main", 1),
                     .plan = "r/smart",
                     .worker = "r/cheap",
                     .explore = "r/cheap",
                     .compact = "r/cheap",
                     .judges = {},
                     .choices = {}});
        staff.run_on(staff.base());
        hub.respond([this](const auto& r) {
            denied.push_back(r.deny_data_collection);
            return say("ok");
        });
    }

    std::expected<provider::Message, provider::Error> ask(std::string ref, std::string agent) {
        provider::Request r;
        r.model = std::move(ref);
        r.messages = {provider::Message{.role = provider::Role::user,
                                        .parts = {provider::Text{"hi"}}}}; // a vendor wants one
        // As the loop sends it: the secret is per session, the agent says who asks.
        r.session_secret = "session-7";
        r.agent = std::move(agent);
        provider::NullSink sink;
        return run_co(
            [](app::StaffedModel& m, provider::Request req, provider::EventSink& out)
                -> asio::awaitable<std::expected<provider::Message, provider::Error>> {
                co_return co_await m.stream(req, out);
            },
            model,
            r,
            sink);
    }

    // One that refuses what it is sent next.
    void refuses(std::string name) {
        auto refusal = fake_error(403, R"({"error":{"code":"content_filter","message":"no"}})");
        refusal.provider = "r";
        refusal.model = std::move(name);
        hub.push(FakeProvider::Reply(std::unexpected(refusal)));
    }

    // As the loop and the compactor ask: each of the list in turn.
    std::expected<provider::Message, provider::Error> ask(provider::Request request,
                                                          std::vector<std::string> list) {
        return run_co(
            [](app::StaffedModel& m, provider::Request req, std::vector<std::string> models)
                -> asio::awaitable<std::expected<provider::Message, provider::Error>> {
                provider::NullSink sink;
                co_return co_await stream_through(
                    m, req, sink, std::move(models), nullptr, [](auto, auto, const auto&) {});
            },
            model,
            request,
            list);
    }

    // Which requests asked for hosts that keep nothing.
    std::vector<bool> denied;

    std::vector<std::string> asked() const {
        std::vector<std::string> out;
        for (const auto& r : hub.requests()) {
            out.push_back(r.model);
        }
        return out;
    }
};

using Refs = std::vector<std::string>;

} // namespace

TEST_CASE("staffed model: a pick that is gone hands over to main for the session, said once",
          "[app][staff]") {
    Rig rig;
    rig.hub.push(FakeProvider::Reply(std::unexpected(fake_error(404, "no such model"))));
    CHECK(rig.ask("r/cheap", "worker:a").has_value());
    CHECK(rig.ask("r/cheap", "worker:b").has_value());
    CHECK(rig.asked() == Refs{"r/cheap", "r/main", "r/main"});
    CHECK(rig.notices == Refs{"r/cheap does not work here (HTTP 404): r/main takes over"});
    CHECK(rig.staff.models_for("worker") == Refs{"r/main"});
    CHECK(rig.model.acting("r/cheap", "worker:c") == "r/main");
}

TEST_CASE("staffed model: a pick whose certificate is ruled out goes, and it is said what to do",
          "[app][staff]") {
    Rig rig; // Failure first: "does not work here (certificate)", and the cure nowhere, not in the
             // log
    rig.hub.push(FakeProvider::Reply(
        std::unexpected(lol::provider::Error{.kind = lol::provider::ErrorKind::trust,
                                             .message = "set to Never Trust",
                                             .fix = "change that in Keychain Access"})));
    CHECK(rig.ask("r/cheap", "worker:a").has_value());
    CHECK(rig.notices == Refs{"r/cheap does not work here (set to Never Trust, fix: change that in "
                              "Keychain Access): r/main takes over"});
}

TEST_CASE("staffed model: a pick's provider that is down is not waited for, main's is",
          "[app][staff]") {
    Rig rig;
    rig.hub.push(FakeProvider::Reply(std::unexpected(fake_error(503, "down"))));
    CHECK(rig.ask("r/cheap", "worker:a").has_value());
    CHECK(rig.ask("r/main", "main").has_value());
    std::vector<bool> waits;
    for (const auto& r : rig.hub.requests()) {
        waits.push_back(r.wait_out_outages);
    }
    // The pick fails at once, main answers and is waited for, as is main's own call.
    CHECK(rig.asked() == Refs{"r/cheap", "r/main", "r/main"});
    CHECK(waits == std::vector<bool>{false, true, true});
    // Down is not gone: the pick is asked again next time.
    CHECK_FALSE(rig.staff.barred("r/cheap"));
    CHECK(rig.notices.empty());
    CHECK(rig.ask("r/cheap", "worker:b").has_value());
    CHECK(rig.asked().back() == "r/cheap");
}

TEST_CASE("staffed model: what is not the pick's fault is not held against it", "[app][staff]") {
    Rig rig;
    auto cut = fake_error(0, "cut");
    cut.output_started = true;
    auto esc = fake_error(0, "");
    esc.kind = provider::ErrorKind::cancelled;
    for (const auto& error : {fake_error(400, "maximum context length is 1000 tokens"), cut, esc}) {
        rig.hub.push(FakeProvider::Reply(std::unexpected(error)));
        CHECK_FALSE(rig.ask("r/cheap", "worker:a").has_value());
    }
    CHECK_FALSE(rig.staff.barred("r/cheap"));
    CHECK(rig.notices.empty());
}

TEST_CASE("staffed model: main answers for a pick whose account pays no more, until it does",
          "[app][staff]") {
    // Failure first: the worker's run ended, and an unattended one with it, though main could go
    // on: at another provider, or for less than the dearer pick asks for.
    Rig rig;
    for (auto error : {fake_error(402, "can only afford 1200 tokens"), fake_error(401, "key")}) {
        error.provider = "r";
        error.model = "cheap";
        rig.hub.push(FakeProvider::Reply(std::unexpected(error)));
        CHECK(rig.ask("r/cheap", "worker:a").has_value());
    }
    CHECK(rig.ask("r/cheap", "worker:a").has_value()); // topped up
    CHECK(rig.asked() == Refs{"r/cheap", "r/main", "r/cheap", "r/main", "r/cheap"});
    CHECK_FALSE(rig.staff.barred("r/cheap"));
    REQUIRE(rig.notices.size() == 1); // once, not at every call
    CHECK(rig.notices[0].contains("r/cheap"));
    CHECK(rig.notices[0].contains("r/main answers"));
    // Main's own account: nobody stands in.
    rig.hub.push(FakeProvider::Reply(std::unexpected(fake_error(402, "pay"))));
    CHECK_FALSE(rig.ask("r/main", "main").has_value());
}

TEST_CASE("staffed model: a model the user named fails as it always did", "[app][staff]") {
    Rig rig;
    for (const auto* ref : {"r/named", "r/main"}) {
        rig.hub.push(FakeProvider::Reply(std::unexpected(fake_error(404, "no such model"))));
        CHECK_FALSE(rig.ask(ref, "worker:a").has_value());
        rig.model.give_up(ref, "malformed tool calls");
        CHECK(rig.model.acting(ref, "worker:a") == ref);
    }
    CHECK(rig.notices.empty());
}

TEST_CASE("staffed model: the planner stops at its limit, and main goes on", "[app][staff]") {
    Rig rig; // $1.00 for the plan
    for (int i = 0; i < 3; ++i) {
        CHECK(rig.ask("r/smart", "plan:docs/plans").has_value());
    }
    CHECK(rig.asked() == Refs{"r/smart", "r/smart", "r/main"});
    CHECK_THAT(rig.model.spent_above(), Catch::Matchers::WithinAbs(1.0, 1e-6));
    REQUIRE(rig.notices.size() == 2);
    CHECK(rig.notices[0] == "planning with r/smart (at most $1.00), coding with main + cheap");
    CHECK(rig.notices[1] ==
          "plan:docs/plans goes on with r/main: $1.00 spent above it in this run");
    // The rest of the $2.00 is for judges and escalations.
    CHECK(rig.model.acting("r/smart", "worker:a") == "r/smart");
    for (int i = 0; i < 2; ++i) {
        CHECK(rig.ask("r/smart", "judge").has_value());
    }
    CHECK(rig.model.acting("r/smart", "worker:a") == "r/main");
    CHECK(rig.model.acting("r/cheap", "worker:a") == "r/cheap"); // never bounded: it saves money
    rig.model.begin_run();
    CHECK(rig.model.acting("r/smart", "plan") == "r/smart");
    CHECK(rig.denied == std::vector<bool>{true, true, false, true, true}); // main is the user's
}

TEST_CASE("staffed model: a pick dearer than main writes no longer reply than at other levels",
          "[app][staff]") {
    // Its limit is looked at between replies: one of 128k tokens could be more than all of it.
    Rig rig;
    std::vector<std::string> longer;
    rig.hub.respond([&](const auto& r) -> FakeProvider::Reply {
        if (r.long_reply) {
            longer.push_back(r.model);
        }
        if (r.model == "r/smart") {
            return std::unexpected(fake_error(503, "down")); // main stands in, and is main
        }
        return say("ok");
    });
    for (const auto* ref : {"r/main", "r/cheap", "r/smart"}) {
        provider::Request request;
        request.messages = {
            provider::Message{.role = provider::Role::user, .parts = {provider::Text{"hi"}}}};
        request.agent = "worker:a";
        request.long_reply = true;
        const auto reply = rig.ask(std::move(request), {ref});
        CHECK(reply.has_value());
    }
    CHECK(rig.asked() == Refs{"r/main", "r/cheap", "r/smart", "r/main"});
    CHECK(longer == Refs{"r/main", "r/cheap", "r/main"});
}

TEST_CASE("staffed model: --max-cost lowers the limits, and an unknown price counts as dear",
          "[app][staff]") {
    const auto limits = app::StaffLimits::under(0.40);
    CHECK(limits.plan == 0.10);
    CHECK(limits.above == 0.20);
    CHECK(app::StaffLimits::under(100.0).above == 2.00);
    CHECK(app::StaffLimits::under(std::nullopt).plan == 1.00);

    Rig rig{{.plan = 1, .above = 0}};
    rig.prices.erase("r/cheap");
    CHECK(rig.model.acting("r/cheap", "worker:a") == "r/main");
}

TEST_CASE("staffed model: a reply that was cut off is billed, and counts toward the limits",
          "[app][staff]") {
    Rig rig; // $1.00 for the plan
    auto cut = fake_error(0, "the connection closed");
    cut.kind = provider::ErrorKind::truncated;
    cut.output_started = true;
    cut.at_most = {.out = 10}; // $0.50
    // Failure first: a planner whose replies were all cut spent without end, none of them counted.
    for (int i = 0; i < 2; ++i) {
        rig.hub.push(FakeProvider::Reply(std::unexpected(cut)));
        CHECK_FALSE(rig.ask("r/smart", "plan").has_value());
    }
    CHECK_THAT(rig.model.spent_above(), Catch::Matchers::WithinAbs(1.0, 1e-6));
    CHECK(rig.model.acting("r/smart", "plan") == "r/main");
}

TEST_CASE("staffed model: a content refusal stops before any automatic switch or retry",
          "[app][staff]") {
    // Failure first: main was asked the same declined request, and could run tools on it.
    Rig rig;
    auto refusal = fake_error(403, R"({"error":{"code":"content_filter","message":"no"}})");
    refusal.output_started = GENERATE(false, true);
    refusal.provider = "r";
    refusal.model = "cheap";
    rig.hub.push(FakeProvider::Reply(std::unexpected(refusal)));
    const auto reply = rig.ask("r/cheap", "worker:a");
    REQUIRE_FALSE(reply.has_value());
    CHECK(provider::refuses_content(reply.error()));
    CHECK(rig.asked() == Refs{"r/cheap"}); // nobody else is called, no tools run
    CHECK_FALSE(rig.staff.barred("r/cheap"));
    CHECK(rig.notices.empty());
    // No model is substituted for one that refused; the model stays picked.
    CHECK(rig.model.acting("r/cheap", "worker:a") == "r/cheap");
    CHECK(rig.model.acting("r/cheap", "worker:b") == "r/cheap");
    // Availability failover is untouched: an outage still hands the call to main.
    rig.hub.push(FakeProvider::Reply(std::unexpected(fake_error(503, "down"))));
    CHECK(rig.ask("r/cheap", "worker:c").has_value());
    CHECK(rig.asked() == Refs{"r/cheap", "r/cheap", "r/main"});
}

TEST_CASE("staffed model: main is not asked again for what it has just refused in a pick's place",
          "[app][staff]") {
    // The agent's list is the pick, then main, who has stood in for it already. Failure first: the
    // same request went to main twice, and was billed twice.
    Rig rig;
    for (const auto* model : {"cheap", "main"}) {
        auto refusal = fake_error(403, R"({"error":{"code":"content_filter","message":"no"}})");
        refusal.provider = "r";
        refusal.model = model;
        rig.hub.push(FakeProvider::Reply(std::unexpected(refusal)));
    }
    provider::Request request;
    request.agent = "worker:a";
    request.messages = {provider::Message{.parts = {provider::Text{"go"}}}}; // else a 400
    std::vector<std::string> switched;
    const auto reply = run_co(
        [](app::StaffedModel& m, provider::Request& req, std::vector<std::string>& to)
            -> asio::awaitable<std::expected<provider::Message, provider::Error>> {
            provider::NullSink sink;
            co_return co_await stream_through(
                m, req, sink, {"r/cheap", "r/main"}, nullptr, [&to](auto, auto next, const auto&) {
                    to.emplace_back(next);
                });
        },
        rig.model,
        request,
        switched);
    CHECK_FALSE(reply.has_value());
    CHECK(provider::refuses_content(reply.error()));
    CHECK(rig.asked() == Refs{"r/cheap"}); // the automatic list stops at the refusal
    CHECK(switched.empty());
}

TEST_CASE("staffed model: a content refusal ends the automatic failover chain", "[app][staff]") {
    Rig rig;
    rig.refuses("cheap");
    std::vector<std::string> switched;
    provider::Request request; // the conversation: the same messages in each request
    request.agent = "worker:a";
    request.messages = {provider::Message{.parts = {provider::Text{"go"}}}}; // else a 400
    const auto reply = run_co(
        [](app::StaffedModel& m, provider::Request& req, std::vector<std::string>& to)
            -> asio::awaitable<std::expected<provider::Message, provider::Error>> {
            provider::NullSink sink;
            co_return co_await stream_through(
                m,
                req,
                sink,
                {"r/cheap", "r/smart", "r/main"},
                nullptr,
                [&to](auto, auto next, const auto&) { to.emplace_back(next); });
        },
        rig.model,
        request,
        switched);
    // Failure first: main answered in the pick's place and the user read of a failover nobody
    // asked for. Now the refusal ends the chain: one provider call and no switch.
    REQUIRE_FALSE(reply.has_value());
    CHECK(provider::refuses_content(reply.error()));
    CHECK(rig.asked() == Refs{"r/cheap"});
    CHECK(switched.empty());
}

namespace {

provider::Request conversation() {
    provider::Request request;
    request.agent = "worker:a";
    request.messages = {provider::Message{.parts = {provider::Text{"go"}}},
                        provider::Message{.parts = {provider::Text{"a page nobody takes"}}}};
    return request;
}

} // namespace

TEST_CASE("staffed model: a refusal of main's is terminal too, with no model in its place",
          "[app][staff]") {
    Rig rig;
    const auto request = conversation();
    rig.refuses("main");
    const auto reply = rig.ask(request, {"r/main"});
    REQUIRE_FALSE(reply.has_value());
    CHECK(provider::refuses_content(reply.error())); // so the agent leaves the output out
    CHECK(rig.asked() == Refs{"r/main"});            // no helper, stand-in or retry
    CHECK(rig.notices.empty());
    // Calling it again with the unchanged request does not send it back to the provider.
    const auto again = rig.ask(request, {"r/main"});
    REQUIRE_FALSE(again.has_value());
    CHECK(provider::refuses_content(again.error()));
    CHECK(rig.asked() == Refs{"r/main"});
}

TEST_CASE("staffed model: main's refusal of a pick's fallback is remembered", "[app][staff]") {
    Rig rig;
    const auto request = conversation();
    rig.hub.push(FakeProvider::Reply(std::unexpected(fake_error(503, "down"))));
    rig.refuses("main");
    const auto first = rig.ask(request, {"r/cheap"});
    REQUIRE_FALSE(first.has_value());
    CHECK(provider::refuses_content(first.error()));
    CHECK(rig.asked() == Refs{"r/cheap", "r/main"});
    // The pick is still down, and main has refused this: it is not asked again.
    rig.hub.push(FakeProvider::Reply(std::unexpected(fake_error(503, "down"))));
    const auto again = rig.ask(request, {"r/cheap"});
    REQUIRE_FALSE(again.has_value());
    CHECK(provider::refuses_content(again.error()));
    CHECK(rig.asked() == Refs{"r/cheap", "r/main", "r/cheap"});
}

TEST_CASE("staffed model: a refused request is not sent again unchanged", "[app][staff]") {
    Rig rig;
    const auto request = conversation();
    rig.refuses("cheap");
    const auto first = rig.ask(request, {"r/cheap"});
    REQUIRE_FALSE(first.has_value());
    CHECK(provider::refuses_content(first.error()));
    const auto again = rig.ask(request, {"r/cheap"});
    REQUIRE_FALSE(again.has_value());
    CHECK(provider::refuses_content(again.error()));
    CHECK(rig.asked() == Refs{"r/cheap"}); // no second provider call
}

TEST_CASE("staffed model: once what was refused is left out, a model is asked again",
          "[app][staff]") {
    // Failure first: the refusal was the agent's for the rest of the run, so "going on without the
    // last tool output" asked nobody, and the worker ended there.
    Rig rig;
    auto request = conversation();
    const std::string first = GENERATE("cheap", "named"); // lol's pick, and one the user named
    const Refs list{"r/" + first, "r/main"};
    rig.refuses(first);
    CHECK_FALSE(rig.ask(request, list).has_value());
    REQUIRE(rig.asked() == Refs{list[0]}); // the automatic list stops at the refusal

    request.messages.edit(1).parts = {provider::Text{"[left out]"}};
    CHECK(rig.ask(request, list).has_value());
    // Once what was refused is left out, the pick is asked itself again; nobody is substituted.
    CHECK(rig.asked() == Refs{list[0], list[0]});
    CHECK(rig.model.acting(list[0], "worker:a") == list[0]);
}

TEST_CASE("staffed model: a summary without what was refused is asked for", "[app][staff]") {
    // Failure first: it got the answer to another request, unasked, and the history was dropped
    // without a summary, each time from then on.
    Rig rig;
    const auto request = conversation();
    rig.refuses("cheap");
    CHECK_FALSE(rig.ask(request, {"r/cheap", "r/main"}).has_value());
    CHECK(rig.asked() == Refs{"r/cheap"});

    provider::Request summary;
    summary.agent = "worker:a";
    summary.messages = {provider::Message{.parts = {provider::Text{"go\n\nSummarise this"}}}};
    CHECK(rig.ask(summary, {"r/cheap"}).has_value());
    CHECK(rig.asked() == Refs{"r/cheap", "r/cheap"});
}

TEST_CASE("failover: a refusal from a stand-in does not reach the automatic tail", "[app][staff]") {
    FakeProvider hub;
    auto refusal = fake_error(403, R"({"error":{"code":"content_filter","message":"no"}})");
    refusal.provider = "r";
    refusal.model = "b"; // the second ref stood in for the first
    hub.push(FakeProvider::Reply(std::unexpected(refusal)));
    hub.push(say("ok")); // would be the automatic tail, if reached
    provider::Request request;
    request.messages = {provider::Message{.parts = {provider::Text{"go"}}}};
    provider::NullSink sink;
    const auto reply = run_co(
        [](FakeProvider& m, provider::Request& req, provider::EventSink& out)
            -> asio::awaitable<std::expected<provider::Message, provider::Error>> {
            co_return co_await stream_through(
                m, req, out, {"r/a", "r/b", "r/main"}, nullptr, {}, 2);
        },
        hub,
        request,
        sink);
    REQUIRE_FALSE(reply.has_value());
    CHECK(provider::refuses_content(reply.error()));
    CHECK(hub.requests().size() == 1);
}

TEST_CASE("failover: who was of no use as a stand-in is not asked again as the next of the list",
          "[app][staff]") {
    FakeProvider hub;
    auto first = fake_error(401, "revoked");
    first.provider = "r";
    first.model = "a";
    first.no_help.push_back(fake_error(402, "pay"));
    first.no_help[0].provider = "r";
    first.no_help[0].model = "b";
    hub.push(FakeProvider::Reply(std::unexpected(first)));
    hub.push(say("ok"));
    provider::Request request;
    request.messages = {provider::Message{.parts = {provider::Text{"go"}}}};
    provider::NullSink sink;
    const auto reply = run_co(
        [](FakeProvider& m, provider::Request& req, provider::EventSink& out)
            -> asio::awaitable<std::expected<provider::Message, provider::Error>> {
            co_return co_await stream_through(m, req, out, {"r/a", "r/b", "r/c"}, nullptr, {}, 3);
        },
        hub,
        request,
        sink);
    REQUIRE(reply.has_value());
    REQUIRE(hub.requests().size() == 2);
    CHECK(hub.requests()[1].model == "r/c");
}

TEST_CASE("failover: what a request breaks on is not hidden by why the next model failed",
          "[app][staff]") {
    auto broken = fake_error(500, "oops");
    broken.provider = "r";
    broken.model = "a";
    broken.only_this = true;
    auto refusal = fake_error(403, R"({"error":{"code":"content_filter","message":"no"}})");
    auto esc = fake_error(0, "");
    esc.kind = provider::ErrorKind::cancelled;
    auto cut = fake_error(0, "cut");
    cut.output_started = true;
    const std::vector<std::pair<provider::Error, bool>> nexts{
        {fake_error(401, "key"), true},
        {fake_error(402, "pay"), true},
        {fake_error(404, "no such model"), true},
        {fake_error(400, "bad"), true},
        {fake_error(429, "limit"), true},
        {refusal, false}, // decided before: it goes no further, and is said as what it is
        {esc, false},
        {cut, false}, // it took the request: a way on of its own
    };
    for (const auto& [next, hidden] : nexts) {
        CAPTURE(next.status, next.body);
        FakeProvider hub;
        hub.push(FakeProvider::Reply(std::unexpected(broken)));
        hub.push(FakeProvider::Reply(std::unexpected(next)));
        provider::Request request;
        request.messages = {provider::Message{.parts = {provider::Text{"go"}}}};
        provider::NullSink sink;
        const auto reply = run_co(
            [](FakeProvider& m, provider::Request& req, provider::EventSink& out)
                -> asio::awaitable<std::expected<provider::Message, provider::Error>> {
                co_return co_await stream_through(m, req, out, {"r/a", "r/b"}, nullptr, {}, 2);
            },
            hub,
            request,
            sink);
        REQUIRE_FALSE(reply.has_value());
        CHECK(reply.error().only_this == hidden);
        CHECK(hub.requests().size() == 2);
    }
}

TEST_CASE("failover: a list that nobody answers ends as a chain does, and names whose error it is",
          "[app][staff]") {
    // Failure first: it was the last one's error, so a refused key hid that the first may be back.
    const auto of = [](provider::Error error, const char* model) {
        error.provider = "r";
        error.model = model;
        return error;
    };
    auto broken = fake_error(500, "oops");
    broken.only_this = true;
    const auto refusal = fake_error(403, R"({"error":{"code":"content_filter","message":"no"}})");

    struct Case {
        provider::Error a;
        provider::Error b;
        std::string whose;
        std::size_t behind; // Error::no_help
    };

    const std::vector<Case> cases{
        {fake_error(503, "down"), fake_error(401, "key"), "r/a", 1},
        {fake_error(401, "key"), fake_error(503, "down"), "r/b", 1},
        {fake_error(503, "down"), fake_error(429, "limit"), "r/b", 0},
        {fake_error(401, "key"), fake_error(404, "no such model"), "r/a", 1},
        {fake_error(401, "key"), broken, "r/b", 1},
        {broken, fake_error(402, "pay"), "r/a", 1},
        {broken, fake_error(400, "bad"), "r/a", 0},
        {refusal, fake_error(401, "key"), "r/a", 0}, // it is not the key
        {fake_error(503, "down"), fake_error(400, "bad"), "r/b", 0},
    };
    for (const auto& c : cases) {
        CAPTURE(c.a.status, c.b.status, c.whose);
        FakeProvider hub;
        hub.push(FakeProvider::Reply(std::unexpected(of(c.a, "a"))));
        hub.push(FakeProvider::Reply(std::unexpected(of(c.b, "b"))));
        provider::Request request;
        request.messages = {provider::Message{.parts = {provider::Text{"go"}}}};
        provider::NullSink sink;
        std::string answered;
        const auto reply = run_co(
            [](FakeProvider& m, provider::Request& req, provider::EventSink& out, std::string& who)
                -> asio::awaitable<std::expected<provider::Message, provider::Error>> {
                co_return co_await stream_through(m, req, out, {"r/a", "r/b"}, &who, {}, 2);
            },
            hub,
            request,
            sink,
            answered);
        REQUIRE_FALSE(reply.has_value());
        CHECK(std::format("{}/{}", reply.error().provider, reply.error().model) == c.whose);
        CHECK(reply.error().no_help.size() == c.behind);
        CHECK(request.model == c.whose);
        CHECK(answered == c.whose);
        CHECK(hub.requests().size() == 2);
    }
}

TEST_CASE("failover: a remembered refusal stops before the automatic tail after an outage",
          "[app][staff]") {
    FakeProvider hub;
    auto refusal = fake_error(403, R"({"error":{"code":"content_filter","message":"no"}})");
    refusal.provider = "r";
    refusal.model = "a";
    hub.push(FakeProvider::Reply(std::unexpected(refusal)));
    hub.push(FakeProvider::Reply(std::unexpected(fake_error(503, "down"))));
    hub.push(say("ok")); // the automatic tail, if reached
    provider::Request request;
    request.messages = {provider::Message{.parts = {provider::Text{"go"}}}};
    provider::NullSink sink;
    const auto reply = run_co(
        [](FakeProvider& m, provider::Request& req, provider::EventSink& out)
            -> asio::awaitable<std::expected<provider::Message, provider::Error>> {
            co_return co_await stream_through(
                m, req, out, {"r/a", "r/b", "r/main"}, nullptr, {}, 2);
        },
        hub,
        request,
        sink);
    REQUIRE_FALSE(reply.has_value());
    CHECK(provider::refuses_content(reply.error()));
    CHECK(hub.requests().size() == 2); // r/a refused, r/b was down, main was never called
}

TEST_CASE("failover: the next model starts anew after one that refused in mid-reply",
          "[app][staff]") {
    struct Restarts final : provider::EventSink {
        int restarts = 0;

        void on_event(const provider::StreamEvent& /*event*/) override {}

        void on_restart() override { ++restarts; }
    };

    FakeProvider hub;
    RecordingObserver observer;
    auto refusal = fake_error(200, R"({"error":{"code":"content_filter","message":"no"}})");
    refusal.kind = provider::ErrorKind::stream;
    refusal.output_started = true;
    hub.push(FakeProvider::Reply(std::unexpected(refusal)));
    hub.push(FakeProvider::Reply(std::unexpected(fake_error(503, "down"))));
    hub.push(say("ok"));
    provider::Request request;
    request.messages = {provider::Message{.parts = {provider::Text{"go"}}}}; // else a 400
    Restarts sink;
    const auto reply = run_co(
        [](FakeProvider& m, provider::Request& req, Restarts& out, Observer& told)
            -> asio::awaitable<std::expected<provider::Message, provider::Error>> {
            co_return co_await stream_through(
                m, req, out, {"r/a", "r/b", "r/c"}, nullptr, failover_notice(told), 3);
        },
        hub,
        request,
        sink,
        observer);
    CHECK(reply.has_value());
    CHECK(sink.restarts == 1); // a 503 had shown nothing
    CHECK(observer.notices ==
          Refs{"▶ failover: r/a → r/b (content refused)", "▶ failover: r/b → r/c (503)"});
}
