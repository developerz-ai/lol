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
    app::StaffLimits limits;
    Billed billed{hub, prices};
    app::StaffedModel model;

    explicit Rig(app::StaffLimits spend = {})
        : limits(spend)
        , model({.model = billed,
                 .staff = staff,
                 .price = [this](std::string_view ref) -> std::optional<provider::Pricing> {
                     const auto it = prices.find(ref);
                     return it != prices.end() ? std::optional{it->second} : std::nullopt;
                 },
                 .notice = [this](const std::string& n) { notices.push_back(n); }},
                spend) {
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

TEST_CASE("staffed model: a pick that refuses the content leaves that agent to main, and stays",
          "[app][staff]") {
    // Failure first: "does not work here (HTTP 403)", and out for the whole run.
    Rig rig;
    auto refusal = fake_error(403, R"({"error":{"code":"content_filter","message":"no"}})");
    refusal.output_started = GENERATE(false, true);
    refusal.provider = "r";
    refusal.model = "cheap";
    rig.hub.push(FakeProvider::Reply(std::unexpected(refusal)));
    for (int i = 0; i < 2; ++i) { // what it refused is in each later request of that agent, too
        CHECK(rig.ask("r/cheap", "worker:a").has_value());
    }
    CHECK(rig.ask("r/cheap", "worker:b").has_value());
    CHECK(rig.asked() == Refs{"r/cheap", "r/main", "r/main", "r/cheap"});
    CHECK_FALSE(rig.staff.barred("r/cheap"));
    REQUIRE(rig.notices.size() == 1);
    CHECK(rig.notices[0].starts_with("r/cheap: refused the content"));
    CHECK(rig.notices[0].ends_with(": worker:a goes on with r/main"));
    rig.model.begin_run();
    CHECK(rig.model.acting("r/cheap", "worker:a") == "r/cheap");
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
    CHECK(rig.asked() == Refs{"r/cheap", "r/main"});
    CHECK(switched.empty());
}

TEST_CASE("staffed model: once main has refused too, the next pick answers for itself",
          "[app][staff]") {
    Rig rig;
    rig.refuses("cheap");
    rig.refuses("main");
    const bool last_too = GENERATE(false, true);
    if (last_too) {
        rig.refuses("smart");
    }
    std::vector<std::string> switched;
    provider::Request request; // the conversation: the same messages in each request
    request.agent = "worker:a";
    request.messages = {provider::Message{.parts = {provider::Text{"go"}}}}; // else a 400
    const auto ask = [&rig, &switched, &request] {
        return run_co(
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
    };
    // Failure first: main in the second one's place too, billed for the same refusal again, and the
    // user read of a failover to a model that nobody asked.
    CHECK(ask().has_value() == !last_too);
    CHECK(rig.asked() == Refs{"r/cheap", "r/main", "r/smart"});
    CHECK(switched == Refs{"r/smart"});
    if (!last_too) {
        CHECK(ask().has_value()); // what two have refused is in its next request, too
        CHECK(rig.asked() == Refs{"r/cheap", "r/main", "r/smart", "r/smart"});
        rig.model.begin_run();
        CHECK(rig.model.acting("r/cheap", "worker:a") == "r/cheap");
    }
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

TEST_CASE("staffed model: what main refused is not sent to it again in any pick's place",
          "[app][staff]") {
    const auto spent = GENERATE(false, true); // what picks may spend above main
    Rig rig{spent ? app::StaffLimits{.plan = 1, .above = 0} : app::StaffLimits{}};
    const auto request = conversation();
    rig.refuses("cheap");
    rig.refuses("main");
    Refs asked{"r/cheap", "r/main"};
    if (!spent) { // the next one is asked, and is down, or not served at all
        const auto status = GENERATE(503, 404);
        rig.hub.push(FakeProvider::Reply(std::unexpected(fake_error(status, "not now"))));
        asked.emplace_back("r/smart");
    }
    // Failure first: main got the same request for each pick that did not answer, and for its own
    // place at the end of the list, billed each time.
    for (int i = 0; i < 2; ++i) {
        const auto reply = rig.ask(request, {"r/cheap", "r/smart", "r/main"});
        REQUIRE_FALSE(reply.has_value());
        CHECK(provider::refuses_content(reply.error())); // so the agent leaves the output out
        CHECK(rig.asked() == asked);
        if (!spent) {
            break; // asked anew each time: it may be back
        }
    }
    CHECK_FALSE(rig.ask(request, {"r/cheap", "r/main"}).has_value());
    CHECK(rig.asked() == asked);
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
    rig.refuses("main");
    CHECK_FALSE(rig.ask(request, list).has_value());
    REQUIRE(rig.asked() == list);

    request.messages.edit(1).parts = {provider::Text{"[left out]"}};
    CHECK(rig.ask(request, list).has_value());
    // Main goes on for a pick that refused; what the user named is asked itself.
    const std::string next = first == "cheap" ? "r/main" : "r/named";
    CHECK(rig.asked() == Refs{list[0], "r/main", next});
    CHECK(rig.model.acting(list[0], "worker:a") == next);
}

TEST_CASE("staffed model: a summary without what was refused is asked for", "[app][staff]") {
    // Failure first: it got the answer to another request, unasked, and the history was dropped
    // without a summary, each time from then on.
    Rig rig;
    const auto request = conversation();
    rig.refuses("cheap");
    rig.refuses("main");
    CHECK_FALSE(rig.ask(request, {"r/cheap", "r/main"}).has_value());

    provider::Request summary;
    summary.agent = "worker:a";
    summary.messages = {provider::Message{.parts = {provider::Text{"go\n\nSummarise this"}}}};
    const bool refused_too = GENERATE(false, true);
    if (refused_too) {
        rig.refuses("main");
    }
    CHECK(rig.ask(summary, {"r/cheap"}).has_value() == !refused_too);
    const Refs so_far{"r/cheap", "r/main", "r/main"};
    REQUIRE(rig.asked() == so_far);
    // The conversation still holds it: neither is sent it again, whatever came of the summary.
    CHECK_FALSE(rig.ask(request, {"r/cheap"}).has_value());
    CHECK(rig.asked() == so_far);
}

namespace {

// What the profile serves beside main: a cheaper one of its own maker, and two of other makers.
void offer_others(Rig& rig) {
    rig.prices.insert({{"r/glm", {.in = 0.5, .out = 0.5, .cache_read = 0.5}},
                       {"r/gpt", {.in = 0, .out = 50'000, .cache_read = 2}}});
    rig.staff.offer({.main = pick("r/main", "main", 1),
                     .plan = "r/main",
                     .worker = "r/main",
                     .explore = "r/main",
                     .compact = "r/main",
                     .judges = {pick("r/mini", "main", 0.1),
                                pick("r/glm", "glm", 0.5),
                                pick("r/main", "main", 1),
                                pick("r/gpt", "gpt", 9)},
                     .choices = {}});
}

provider::Request mains_request() {
    auto request = conversation();
    request.agent = "main";
    return request;
}

} // namespace

TEST_CASE("staffed model: what main declines another maker's model takes, as it is",
          "[app][staff]") {
    // Failure first: the run ended there, "after `/model` with another model".
    Rig rig;
    offer_others(rig);
    auto request = mains_request();
    rig.refuses("main");
    REQUIRE(rig.ask(request, {"r/main"}).has_value());
    CHECK(rig.asked() == Refs{"r/main", "r/glm"}); // not its own maker's
    CHECK(rig.hub.requests()[1].messages == request.messages);
    CHECK(rig.denied == std::vector{true}); // lol's pick: a host that keeps nothing
    REQUIRE(rig.notices.size() == 1);
    CHECK(rig.notices[0].starts_with("r/main: refused the content"));
    CHECK(rig.notices[0].ends_with(": main goes on with r/glm until that has left the "
                                   "conversation"));

    // It is in each later request, too: main is not billed for the same refusal again.
    request.messages.push_back(provider::Message{.parts = {provider::Text{"go on"}}});
    REQUIRE(rig.ask(request, {"r/main"}).has_value());
    CHECK(rig.asked() == Refs{"r/main", "r/glm", "r/glm"});
    CHECK(rig.model.acting("r/main", "main") == "r/glm");
    CHECK(rig.model.acting("r/main", "worker:a") == "r/main"); // another conversation
    CHECK(rig.notices.size() == 1);

    request.messages.edit(1).parts = {provider::Text{"[summarised]"}};
    REQUIRE(rig.ask(request, {"r/main"}).has_value());
    CHECK(rig.asked().back() == "r/main");
    CHECK(rig.model.acting("r/main", "main") == "r/main");
}

TEST_CASE("staffed model: what every maker declines ends as main's refusal, each asked once",
          "[app][staff]") {
    Rig rig;
    offer_others(rig);
    const auto request = mains_request();
    for (const auto* name : {"main", "glm", "gpt"}) {
        rig.refuses(name);
    }
    for (int i = 0; i < 2; ++i) {
        const auto reply = rig.ask(request, {"r/main"});
        REQUIRE_FALSE(reply.has_value());
        CHECK(provider::refuses_content(reply.error())); // so the agent leaves the output out
        CHECK(reply.error().model == "main");
        CHECK(rig.asked() == Refs{"r/main", "r/glm", "r/gpt"});
    }
    CHECK(rig.notices.empty());
}

TEST_CASE("staffed model: nobody stands in for main when the user wants no other model",
          "[app][staff]") {
    Rig rig;
    offer_others(rig);
    rig.staff.keep_all_on_main();
    rig.refuses("main");
    CHECK_FALSE(rig.ask(mains_request(), {"r/main"}).has_value());
    CHECK(rig.asked() == Refs{"r/main"});
}

TEST_CASE("staffed model: whoever stands in for main may be down, dear or not served",
          "[app][staff]") {
    Rig rig{GENERATE(false, true) ? app::StaffLimits{} : app::StaffLimits{.plan = 1, .above = 0}};
    const bool may_spend = rig.limits.above > 0;
    offer_others(rig);
    const auto request = mains_request();
    rig.refuses("main");
    SECTION("down: the next one, and with nobody left it is waited for") {
        rig.hub.push(FakeProvider::Reply(std::unexpected(fake_error(503, "not now"))));
        REQUIRE(rig.ask(request, {"r/main"}).has_value());
        CHECK(rig.asked().back() == (may_spend ? "r/gpt" : "r/glm"));
        CHECK(rig.hub.requests().back().wait_out_outages == !may_spend);
        CHECK_FALSE(rig.staff.barred("r/glm"));
    }
    SECTION("not served: out for the session") {
        rig.hub.push(FakeProvider::Reply(std::unexpected(fake_error(404, "no such model"))));
        CHECK(rig.ask(request, {"r/main"}).has_value() == may_spend);
        CHECK(rig.staff.barred("r/glm"));
    }
    SECTION("Esc ends it there") {
        auto esc = fake_error(0, "");
        esc.kind = provider::ErrorKind::cancelled;
        rig.hub.push(FakeProvider::Reply(std::unexpected(esc)));
        const auto reply = rig.ask(request, {"r/main"});
        REQUIRE_FALSE(reply.has_value());
        CHECK(reply.error().kind == provider::ErrorKind::cancelled);
        CHECK(rig.asked() == Refs{"r/main", "r/glm"});
    }
}

TEST_CASE("staffed model: one that was down is not asked again past what may be spent above main",
          "[app][staff]") {
    // Failure first: the limit was checked before each first try only, so the wait for the one that
    // was down went on after another's billed refusal had used it up.
    Rig rig;
    offer_others(rig);
    rig.prices.insert_or_assign("r/glm",
                                provider::Pricing{.in = 0, .out = 50'000, .cache_read = 2});
    rig.refuses("main");
    rig.hub.push(FakeProvider::Reply(std::unexpected(fake_error(503, "not now"))));
    auto billed = fake_error(403, R"({"error":{"code":"content_filter","message":"no"}})");
    billed.provider = "r";
    billed.model = "gpt";
    billed.at_most.out = GENERATE(10, 50); // $0.50, and $2.50 of the $2.00 there are
    const bool left = billed.at_most.out == 10;
    rig.hub.push(FakeProvider::Reply(std::unexpected(billed)));
    CHECK(rig.ask(mains_request(), {"r/main"}).has_value() == left);
    CHECK(rig.asked() ==
          (left ? Refs{"r/main", "r/glm", "r/gpt", "r/glm"} : Refs{"r/main", "r/glm", "r/gpt"}));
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
                m, req, out, {"r/a", "r/b", "r/c"}, nullptr, failover_notice(told));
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
