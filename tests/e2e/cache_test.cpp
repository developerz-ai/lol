// What a conversation costs is what the vendor has to read anew: a cached token costs a tenth, a
// written one a quarter more. The cache holds a request's beginning to the byte, so each request of
// an agent must repeat the one before it: over a run's steps, a new line, a resume, a staff change,
// and a summary's own request. Read from the bodies the real binary sends.
#include "lol/store/db.hpp"

#include "support/anthropic_sse.hpp"
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/scripted_model.hpp"

#include <SQLiteCpp/Database.h>
#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::e2e;
namespace json = boost::json;

namespace {

constexpr std::string_view kJudge = "You are the judge of an autonomous engineering run";
constexpr std::string_view kSubagent = "agent on a team run by a coordinator";
constexpr std::string_view kSummary = "Summarise this session so an agent";
constexpr std::string_view kPulse = "ETA";

// A value without cache marks, which move and are no part of what is cached; a content that is one
// text reads as the string it is.
json::value unmarked(const json::value& v) {
    if (const auto* list = v.if_array()) {
        json::array out;
        for (const auto& e : *list) {
            out.push_back(unmarked(e));
        }
        return out;
    }
    const auto* o = v.if_object();
    if (o == nullptr) {
        return v;
    }
    json::object out;
    for (const auto& [key, value] : *o) {
        if (key == "cache_control") {
            continue;
        }
        auto plain = unmarked(value);
        if (const auto* parts = key == "content" ? plain.if_array() : nullptr;
            parts != nullptr && parts->size() == 1 && parts->front().is_object() &&
            parts->front().get_object().size() == 2 &&
            parts->front().get_object().contains("text")) {
            auto text = parts->front().get_object().at("text");
            plain = std::move(text);
        }
        out[key] = std::move(plain);
    }
    return out;
}

struct Asked {
    std::string raw;
    std::string model;
    std::string before; // tools, then system: what stands in front of the conversation
    std::string stable; // tools and the system prompt's first block
    std::vector<std::string> messages;
    std::vector<std::string> blocks; // of all messages: the cache ends at one, not at a message

    explicit Asked(std::string body) : raw(std::move(body)) {
        const auto o = json::parse(raw).as_object();
        model = std::string{o.at("model").as_string()};
        const auto* tools = o.if_contains("tools");
        before = tools != nullptr ? json::serialize(unmarked(*tools)) : std::string{};
        stable = before;
        if (const auto* system = o.if_contains("system"); system != nullptr) {
            const auto plain = unmarked(*system);
            before += json::serialize(plain);
            stable += json::serialize(plain.is_array() ? plain.get_array().at(0) : plain);
        }
        for (const auto& m : o.at("messages").as_array()) {
            const auto plain = unmarked(m).as_object();
            messages.push_back(json::serialize(plain));
            const auto role = std::string{plain.at("role").as_string()};
            const auto& content = plain.at("content");
            if (const auto* parts = content.if_array()) {
                for (const auto& part : *parts) {
                    blocks.push_back(role + json::serialize(part));
                }
            } else {
                blocks.push_back(
                    role + json::serialize(json::object{{"type", "text"}, {"text", content}}));
            }
        }
    }

    [[nodiscard]] bool main() const {
        return !raw.contains(kJudge) && !raw.contains(kSubagent) && !raw.contains(kSummary) &&
               raw.contains("\"tools\"");
    }
};

std::vector<Asked> all_of(const std::vector<HttpRequest>& requests) {
    std::vector<Asked> out;
    for (const auto& r : requests) {
        if (r.method == "POST" && r.target.contains("/messages") && r.body.contains("\"stream\"") &&
            !(r.body.contains(kPulse) && !r.body.contains("\"tools\""))) {
            out.emplace_back(r.body);
        }
    }
    return out;
}

std::vector<Asked> all_of(const std::vector<std::string>& bodies) {
    std::vector<Asked> out;
    for (const auto& body : bodies) {
        if (body.contains("\"stream\"") &&
            !(body.contains(kPulse) && !body.contains("\"tools\""))) {
            out.emplace_back(body);
        }
    }
    return out;
}

std::vector<Asked> mains(std::vector<Asked> asked) {
    std::erase_if(asked, [](const Asked& a) { return !a.main(); });
    return asked;
}

// `next` starts with all of `last`: nothing the vendor has is read as new.
void check_repeats(const Asked& last, const Asked& next) {
    CHECK(next.model == last.model);
    CHECK(next.before == last.before);
    REQUIRE(next.blocks.size() >= last.blocks.size());
    for (std::size_t i = 0; i < last.blocks.size(); ++i) {
        CAPTURE(i);
        CHECK(next.blocks[i] == last.blocks[i]);
    }
}

void check_chain(const std::vector<Asked>& asked) {
    for (std::size_t i = 1; i < asked.size(); ++i) {
        INFO("request " << i << " of " << asked.size());
        check_repeats(asked[i - 1], asked[i]);
    }
}

Say done(std::string_view first) {
    return Say{std::string{first} + "\nChanged: nothing.\nVerified: nothing to run.\nDeferred: "
                                    "nothing.\nNext: nothing."};
}

Call bash(std::string id, std::string_view command) {
    return Call{std::move(id), "bash", std::format(R"({{"command":{}}})", json_quote(command))};
}

struct World {
    ScriptedModel model{"claude-opus-5-5"}; // its thinking is taken back behind its own prefix only
    std::unique_ptr<FakeProvider> provider;
    std::unique_ptr<FixtureRepo> repo;
    std::unique_ptr<LolWorld> world;

    using Between = std::function<HttpResponse(const Responder&, const HttpRequest&)>;

    // `between`: answers a request itself, or hands it to the script.
    void start(Between between = [](const Responder& answer, const HttpRequest& r) {
        return answer(r);
    }) {
        model.judge({ScriptedModel::met()}).reasons();
        auto fake = FakeProvider::start([answer = model.responder(), between = std::move(between)](
                                            const HttpRequest& r) { return between(answer, r); });
        REQUIRE(fake.has_value());
        provider = std::move(*fake);
        auto made = FixtureRepo::create("calc", {.with_origin = false});
        REQUIRE(made.has_value());
        repo = std::make_unique<FixtureRepo>(std::move(*made));
        world = std::make_unique<LolWorld>(provider->base_url());
    }

    void run(std::vector<std::string> args) const {
        const auto ran = world->run(repo->root(), std::move(args));
        REQUIRE(ran.has_value());
        INFO(show(*ran));
        INFO(model.misses_text());
        CHECK(provider->refusals_text().empty());
        REQUIRE(ran->exit.code == 0);
    }

    void sql(const std::string& statement) const {
        auto db = lol::store::Db::open(world->home() / ".lol" / "lol.db");
        REQUIRE(db.has_value());
        CHECK(db->raw().exec(statement) >= 0);
    }
};

} // namespace

TEST_CASE("e2e: a resume goes on behind the prompt the conversation is cached with",
          "[e2e][cache]") {
    // Failure first: a new scratchpad, git line and date stood in front of the history and its
    // thinking was dropped, so `lol -c` paid for all of it as new.
    World w;
    w.model.main({{Think{"first"}, bash("a1", "ls")},
                  {Think{"second"}, done("one")},
                  {Think{"third"}, bash("b1", "ls -a")},
                  {done("two")},
                  {done("three")},
                  {done("four")}});
    w.start();
    w.run({"-p", "look around"});
    REQUIRE(w.repo->run({"touch", "new-file"}).has_value()); // git and the tree say something else
    w.run({"-c", "-p", "and the hidden ones"});
    const auto asked = mains(all_of(w.provider->requests()));
    REQUIRE(asked.size() == 4);
    check_chain(asked);
    CHECK(asked[2].raw.contains("\"thinking\":\"first\""));
    // Main knows of what is new: the old scratchpad was deleted with the lol that made it.
    const auto& told = asked[2].messages.back();
    CHECK(told.contains("and the hidden ones"));
    CHECK(told.contains("- scratchpad: "));
    CHECK(told.contains("- git: "));
    CHECK_FALSE(asked[2].messages[asked[2].messages.size() - 3].contains("- scratchpad: "));

    // A day later nothing is cached: the prompt says how things are.
    w.sql("UPDATE sessions SET run_json = json_set(run_json, '$.sent.at', 1)");
    w.run({"-c", "-p", "once more"});
    const auto later = mains(all_of(w.provider->requests())).back();
    CHECK(later.before != asked.back().before);
    CHECK_FALSE(later.messages.back().contains("The environment in your system prompt"));

    // A record that makes no sense costs the cache, never the resume.
    w.sql("UPDATE sessions SET run_json = json_set(run_json, '$.sent', 'x')");
    w.run({"-c", "-p", "and again"});
}

TEST_CASE("e2e: a history that is not stored as it was sent is sent as new", "[e2e][cache]") {
    // The key a command printed is masked in lol.db: the thinking after it was signed behind the
    // key, and the vendor refuses it behind the mask.
    World w;
    w.model.main({{bash("a1", "echo e2e-not-a-real-key")},
                  {Think{"after the key"}, bash("a2", "true")},
                  {done("one")},
                  {done("two")}});
    w.start();
    w.run({"-p", "show the key"});
    w.run({"-c", "-p", "go on"}); // refusals are checked in run()
    const auto asked = mains(all_of(w.provider->requests()));
    CHECK_FALSE(asked.back().raw.contains("after the key"));
}

TEST_CASE("e2e: the next line and a staff change repeat the conversation, and /compact reads it",
          "[e2e][cache]") {
    // Failure first: every line the user typed began with a fresh agent, which dropped the
    // thinking of all the turns before it.
    ScriptedModel model{"claude-opus-5-5"};
    model.also_lists("claude-sonnet-5-5")
        .main({{Think{"first"}, bash("a1", "ls")},
               {Think{"second"}, done("one")},
               {Think{"third"}, bash("b1", "ls -a")},
               {done("two")},
               {Think{"fourth"}, done("three")},
               {done("four")},
               {done("four")}}) // the script counts replies, and the summary comes with one
        .judge({ScriptedModel::met()})
        .reasons();
    Repl repl{model};
    repl.world().set("LOL_AUTO_STAFF=0");
    repl.start({"-m", "env.anthropic/claude-opus-5-5"});
    const auto say = [&repl](std::string_view line) {
        repl.mark();
        repl.type(line);
        REQUIRE(repl.done());
    };
    say("look around");
    say("and the hidden ones");
    say("with workers on sonnet, say three");
    const auto lines = mains(all_of(repl.asked()));
    INFO(model.misses_text());
    REQUIRE(lines.size() == 5);
    check_chain(lines);
    CHECK(lines.back().raw.contains("\"thinking\":\"first\""));

    repl.mark();
    repl.type("/compact");
    REQUIRE(repl.shows("compacted"));
    const auto all = all_of(repl.asked());
    const auto summary =
        std::ranges::find_if(all, [](const Asked& a) { return a.raw.contains(kSummary); });
    REQUIRE(summary != all.end());
    check_repeats(lines.back(), *summary);

    say("and four"); // the summary took the place of what was cached; the prompt before it stays
    CHECK(mains(all_of(repl.asked())).back().stable == lines.back().stable);
    REQUIRE(repl.quit());
}

TEST_CASE("e2e: agents of one role share their prompt and tools", "[e2e][cache]") {
    // Failure first: the role, the files and the environment were in one block with the prompt, so
    // each worker wrote the prompt, the project's instructions and the skills to the cache again.
    World w;
    w.model.main({{Call{"t1", "task", R"({"role":"worker","prompt":"CODE-ONE","why":"a"})"}},
                  {Call{"t2", "task", R"({"role":"worker","prompt":"CODE-TWO","why":"b"})"}},
                  {done("both")}});
    w.model.agent("CODE-ONE", {{bash("w1", "ls")}, {Say{"Status: done"}}});
    w.model.agent("CODE-TWO", {{bash("w2", "ls")}, {Say{"Status: done"}}});
    w.start();
    w.run({"-p", "two slices"});
    auto workers = all_of(w.provider->requests());
    std::erase_if(workers, [](const Asked& a) { return !a.raw.contains(kSubagent); });
    REQUIRE(workers.size() == 4);
    CHECK(workers[0].stable == workers[2].stable);
    CHECK(workers[0].stable.size() > 8'000);
    CHECK(workers[0].before != workers[2].before); // each its own why
    check_repeats(workers[0], workers[1]);
    check_repeats(workers[2], workers[3]);
}

TEST_CASE("e2e: a compaction's summary reads the conversation from the cache", "[e2e][cache]") {
    // Failure first: old tool output was cut from the history before the summary was asked for, so
    // the summary paid the full price for a context that was cached a moment before.
    // Two files a turn, over the threshold before any of them is old enough to be cut out.
    constexpr int kTurns = 12;
    // The user edits CLAUDE.md meanwhile: main is told, and the summary brings the prompt of now.
    const bool edited = GENERATE(false, true);
    CAPTURE(edited);
    World w;
    std::vector<ScriptedModel::Turn> turns;
    for (int i = 0; i < kTurns; ++i) {
        const auto read = [&](int file) {
            return Call{
                std::format("r{}", file), "read", std::format(R"({{"path":"big{}.txt"}})", file)};
        };
        turns.push_back({Think{std::format("t{}", i)}, read(2 * i), read(2 * i + 1)});
    }
    turns.push_back({done("read")});
    w.model.main(turns).context(100'000).counts_input();
    bool summed_up = false; // main is done then: its turns are counted by the history it has left
    bool to_edit = edited;
    w.start([&summed_up, &to_edit, &w](const Responder& answer, const HttpRequest& r) {
        if (r.body.contains("\"tools\"") && std::exchange(to_edit, false)) {
            std::ofstream(w.repo->root() / "CLAUDE.md") << "RULE-MID-RUN";
        }
        if (summed_up && r.body.contains("\"tools\"") && !r.body.contains(kSummary)) {
            const std::vector<Block> last{done("read")};
            return HttpResponse{.status = 200,
                                .content_type = "text/event-stream",
                                .body = anthropic_sse(last, "claude-opus-5-5"),
                                .event_gap = {}};
        }
        summed_up = summed_up || r.body.contains(kSummary);
        return answer(r);
    });
    for (int i = 0; i < 2 * kTurns; ++i) {
        std::ofstream out(w.repo->root() / std::format("big{}.txt", i));
        for (int line = 0; line < 145; ++line) {
            out << std::format("line {} of file {}: some words to read here, some words to read "
                               "here, some words to read\n",
                               line,
                               i);
        }
    }
    w.run({"-p", "read them all"});
    const auto all = all_of(w.provider->requests());
    const auto summary =
        std::ranges::find_if(all, [](const Asked& a) { return a.raw.contains(kSummary); });
    REQUIRE(summary != all.end());
    REQUIRE(summary != all.begin());
    const auto before = std::prev(summary);
    check_repeats(*before, *summary);
    const auto after = std::ranges::find_if(
        std::next(summary), all.end(), [](const Asked& a) { return a.main(); });
    REQUIRE(after != all.end());
    CHECK((after->stable == before->stable) != edited);
    CHECK_FALSE(before->stable.contains("RULE-MID-RUN"));
    CHECK(after->stable.contains("RULE-MID-RUN") == edited);
    CHECK(after->messages.size() < before->messages.size());
}
