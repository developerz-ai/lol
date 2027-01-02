// What the app lends the tools: the skills index, the heavy queue, the gate commands.
#include "lol/app/tool_services.hpp"
#include "lol/app/unfinished.hpp"
#include "lol/store/db.hpp"
#include "lol/store/heavy.hpp"

#include "support/agent_fakes.hpp"
#include "support/temp_dir.hpp"
#include "support/tools_fakes.hpp"

#include <SQLiteCpp/SQLiteCpp.h>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <string>
#include <vector>

using namespace lol;
using namespace lol::app;

TEST_CASE("skills: a file that went since the index was built is not found", "[app]") {
    const test::TempDir dir;
    const auto path = dir.path() / "SKILL.md";
    std::ofstream(path) << "body";
    agent::imports::SkillCatalog catalog;
    catalog.skills = {{.name = "ours", .description = {}, .path = path.string(), .builtin = false}};
    const auto library = prompt::Library::builtin();
    const SkillIndex skills(catalog, library);
    CHECK_FALSE(skills.find("other"));
    const auto found = skills.find("ours").value_or(tools::SkillBody{});
    CHECK(found.text == "body");
    CHECK(found.dir == dir.path());
    std::filesystem::remove(path);
    CHECK_FALSE(skills.find("ours"));
}

TEST_CASE("skills: a catalog read again is what the next lookup sees", "[app]") {
    const test::TempDir dir;
    const auto path = dir.path() / "SKILL.md";
    std::ofstream(path) << "body";
    const auto library = prompt::Library::builtin();
    SkillIndex skills({}, library);
    CHECK_FALSE(skills.find("ours")); // not in the index the session began with
    agent::imports::SkillCatalog catalog;
    catalog.skills = {{.name = "ours", .description = {}, .path = path.string(), .builtin = false}};
    skills.use(std::move(catalog));
    CHECK(skills.find("ours").value_or(tools::SkillBody{}).text == "body");
    CHECK(skills.names() == std::vector<std::string>{"ours"});
}

TEST_CASE("heavy queue: one command at a time per slot; Esc leaves the queue", "[app]") {
    const test::TempDir dir;
    const auto open = [&] {
        auto db = store::Db::open(dir.path() / "lol.db");
        REQUIRE(db.has_value());
        return std::move(*db);
    };
    HeavyQueue queue(dir.path() / "lol.db", "/repo", 1, 1);
    auto ledger = open();
    boost::asio::io_context io;
    auto first = test::run(io, queue.acquire("a", {}));
    REQUIRE(first.has_value());

    boost::asio::cancellation_signal esc;
    auto second = boost::asio::co_spawn(
        io,
        queue.acquire("b", {}),
        boost::asio::bind_cancellation_slot(esc.slot(), boost::asio::use_future));
    const auto waiting = [&] {
        return ledger.raw().execAndGet("SELECT COUNT(*) FROM heavy_queue").getInt();
    };
    REQUIRE(test::run_until(io, [&] { return waiting() == 1; }));
    esc.emit(boost::asio::cancellation_type::terminal);
    REQUIRE(test::run_until(
        io, [&] { return second.wait_for(std::chrono::seconds{0}) == std::future_status::ready; }));
    CHECK_THROWS((void)second.get());
    CHECK(waiting() == 0);

    first->reset();
    CHECK(store::heavy::holders(ledger).value().empty());
    CHECK(test::run(io, queue.acquire("c", {})).has_value());
}

TEST_CASE("heavy queue: another lol holding lol.db's write lock is a wait, not a failure",
          "[app]") {
    // Proves: a queue whose lol.db stays busy past the busy wait (short here) looks again instead
    // of failing the command, and has its slot once the lock is gone.
    constexpr std::chrono::milliseconds kBusyWait{50};
    const test::TempDir dir;
    const auto open = [&] {
        auto db = store::Db::open(dir.path() / "lol.db", kBusyWait);
        REQUIRE(db.has_value());
        return std::move(*db);
    };
    HeavyQueue queue(
        dir.path() / "lol.db", "/repo", 1, 1, std::chrono::milliseconds{10}, kBusyWait);
    auto other = open();
    other.raw().exec("BEGIN IMMEDIATE"); // past several busy waits
    boost::asio::io_context io;
    auto waiting = boost::asio::co_spawn(io, queue.acquire("build", {}), boost::asio::use_future);
    (void)test::run_until(io, [] { return false; }, 4 * kBusyWait);
    REQUIRE(waiting.wait_for(std::chrono::seconds{0}) == std::future_status::timeout);
    other.raw().exec("COMMIT");
    REQUIRE(test::run_until(io, [&] {
        return waiting.wait_for(std::chrono::seconds{0}) == std::future_status::ready;
    }));
    auto lease = waiting.get();
    CHECK(lease.has_value());
}

TEST_CASE("heavy queue: once a newer lol migrated lol.db, a command runs without a slot", "[app]") {
    // It was updated while this one works, and this one opens lol.db for its first build only now.
    const test::TempDir dir;
    const auto path = dir.path() / "lol.db";
    const int newer = store::schema_version() + 1;
    REQUIRE(store::Db::open(path).has_value());
    SQLite::Database raw(path.string(), SQLite::OPEN_READWRITE);
    raw.exec(std::format("PRAGMA user_version = {}", newer));

    HeavyQueue queue(path, "/repo", 1, 1);
    boost::asio::io_context io;
    const auto first = test::run(io, queue.acquire("make test", {}));
    INFO((first.has_value() ? std::string{} : first.error()));
    REQUIRE(first.has_value());
    CHECK(test::run(io, queue.acquire("make test", {})).has_value());
    CHECK(test::run(io, queue.acquire_small("pytest tests/test_a.py", {})).has_value());
    CHECK(raw.execAndGet("PRAGMA user_version").getInt() == newer);
    CHECK(raw.execAndGet("SELECT COUNT(*) FROM heavy_slots").getInt() == 0);
}

TEST_CASE("heavy queue: a single test file waits in the small pool, never behind a gate", "[app]") {
    const test::TempDir dir;
    const auto open = [&] {
        auto db = store::Db::open(dir.path() / "lol.db");
        REQUIRE(db.has_value());
        return std::move(*db);
    };
    HeavyQueue queue(dir.path() / "lol.db", "/repo", 1, 1, std::chrono::milliseconds{10});
    auto ledger = open();
    boost::asio::io_context io;
    auto gate = test::run(io, queue.acquire("bin/check", {}));
    REQUIRE(gate.has_value());
    // The heavy pool is full; the small one is not. Polled with a deadline: a small run that
    // waited behind the gate would fail here, not hang the shard.
    auto first_small = boost::asio::co_spawn(
        io, queue.acquire_small("pytest tests/test_a.py", {}), boost::asio::use_future);
    REQUIRE(test::run_until(io, [&] {
        return first_small.wait_for(std::chrono::seconds{0}) == std::future_status::ready;
    }));
    auto one = first_small.get();
    REQUIRE(one.has_value());
    const auto in_pool = [&](std::string_view table, std::string_view pool) {
        SQLite::Statement q(ledger.raw(),
                            std::format("SELECT COUNT(*) FROM {} WHERE pool = ?", table));
        q.bind(1, std::string{pool});
        REQUIRE(q.executeStep());
        return q.getColumn(0).getInt();
    };
    CHECK(in_pool("heavy_slots", store::heavy::kHeavyPool) == 1);
    CHECK(in_pool("heavy_slots", store::heavy::kSmallPool) == 1);

    // A second small one waits for the first, not for the gate.
    auto two = boost::asio::co_spawn(
        io, queue.acquire_small("pytest tests/test_b.py", {}), boost::asio::use_future);
    REQUIRE(
        test::run_until(io, [&] { return in_pool("heavy_queue", store::heavy::kSmallPool) == 1; }));
    one->reset();
    REQUIRE(test::run_until(
        io, [&] { return two.wait_for(std::chrono::seconds{0}) == std::future_status::ready; }));
    CHECK(two.get().has_value());
    CHECK(in_pool("heavy_slots", store::heavy::kHeavyPool) == 1); // the gate held throughout
}

TEST_CASE("heavy queue: a command that waits is told of once, with who has the slot of its pool",
          "[app]") {
    const test::TempDir dir;
    HeavyQueue api(dir.path() / "lol.db", "/work/api", 1, 1, std::chrono::milliseconds{10});
    HeavyQueue web(dir.path() / "lol.db", "/work/web", 1, 1, std::chrono::milliseconds{10});
    boost::asio::io_context io;
    std::vector<tools::HeavyWait> told;
    const auto tell = [&told](const tools::HeavyWait& wait) { told.push_back(wait); };
    auto gate = test::run(io, api.acquire("bin/check", tell));
    auto one = test::run(io, api.acquire_small("pytest tests/test_a.py", tell));
    REQUIRE(gate.has_value());
    REQUIRE(one.has_value());
    CHECK(told.empty()); // each had its slot at once

    const auto over = [&io](auto& waiting) {
        return test::run_until(io, [&] {
            return waiting.wait_for(std::chrono::seconds{0}) == std::future_status::ready;
        });
    };
    auto two = boost::asio::co_spawn(
        io, web.acquire_small("pytest tests/test_b.py", tell), boost::asio::use_future);
    REQUIRE(test::run_until(io, [&] { return !told.empty(); }));
    CHECK(told.back().holder == "pytest tests/test_a.py"); // not the gate: that is not in its way
    CHECK(told.back().repo == "/work/api");
    CHECK(told.back().ahead == 0);
    auto three = boost::asio::co_spawn(
        io, web.acquire_small("pytest tests/test_c.py", tell), boost::asio::use_future);
    REQUIRE(test::run_until(io, [&] { return told.size() == 2; }));
    CHECK(told.back().ahead == 1);
    one->reset();
    REQUIRE(over(two));
    two.get()->reset();
    REQUIRE(over(three));
    CHECK(three.get().has_value());
    CHECK(told.size() == 2);
}

TEST_CASE("page reader: what of a long page was not read stands in the answer", "[app]") {
    namespace fakes = lol::agent::test;
    fakes::FakeProvider model;
    PageReader reader(
        model, [] { return std::string("cheap"); }, "Question: {{question}}\nPage:\n{{page}}");
    const auto ask = [&](std::string_view page) {
        return fakes::run_async([&](auto) { return reader.answer("which version?", page); });
    };
    model.push(fakes::say("2.1"));
    CHECK(ask("version 2.1") == "2.1");
    model.push(fakes::say("2.1"));
    const auto cut = ask(std::string(700UZ * 1024, 'p'));
    REQUIRE(cut);
    CHECK(cut->starts_with("2.1\n"));
    CHECK(cut->contains("only the first 200 KB of 700 KB were read"));
    const auto sent = model.requests();
    REQUIRE(sent.size() == 2);
    // Failure first: 169k tokens went out whole, and the reply's 4,096 were all thinking.
    CHECK(fakes::last_text(sent[1]).size() < 201UZ * 1024);
    CHECK(sent[1].reasoning == provider::Reasoning::low);
    CHECK(sent[1].max_tokens >= 8192);
}

TEST_CASE("gate commands: the lines of the Commands block that say gate", "[app]") {
    CHECK(gate_commands("no block").empty());
    const auto gates = gate_commands("# x\n\nrun `make ci`  # the gate\n\n## Commands\n```bash\n"
                                     "bin/dev -v      # debug build + run\n"
                                     "bin/land <pr>   # scoped gate: those files\n"
                                     "make ci         # THE Gate\n```\n## Rules\nx  # gate\n");
    CHECK(gates == std::vector<std::string>{"bin/land", "make ci"});
}

TEST_CASE("unfinished run: its stored form comes back; broken text is an empty state", "[app]") {
    const WorkState state{
        .run = Unfinished{.goal = "g \"q\"",
                          .done_when = {"a", "b"},
                          .gaps = {"c"},
                          .model = "p/m",
                          .plan = {.dir = "docs/plans/1-x",
                                   .open_prs = {4},
                                   .merged_prs = {2, 3},
                                   .landed = true,
                                   .handed_over = true},
                          .judged = true,
                          .paused = true,
                          .user_work =
                              guards::UserWork{
                                  .root = "/r",
                                  .files = {{.path = "a \"b\" 100%41 caf\xe9",
                                             .hash = 0xffff'ffff'ffff'fffe,
                                             .untracked = true},
                                            {.path = "c", .hash = 0, .untracked = false},
                                            {.path = "d/", .hash = {}, .untracked = true}},
                                  .incomplete = "why",
                                  .as_of = 1'797'400'000'123'456'789},
                          .start_commit = "abc123",
                          .started_at = 1'797'400'000'000'000'001,
                          .stop_commit = "def456",
                          .decided = {{.question = "q?", .answer = "yes", .by_user = true},
                                      {.question = "r", .answer = "no"}},
                          .begun = true,
                          .asked = true},
        .todo = {{.text = "t", .status = tools::TodoStatus::done}}};
    const auto back = work_state_from(to_json(state));
    CHECK(back.run == state.run);
    // A compaction may have dropped the answers: whoever goes on is told again.
    const auto told = back.run.transform([](const auto& run) { return after_resume(run, ""); });
    CHECK(told.value_or("").contains("- q? yes\n- r: no (default)"));
    // It stopped to ask: the next line is the answers (decision 017).
    CHECK(back.run.transform([](const auto& run) { return after_resume(run, "pages"); })
              .value_or("")
              .contains("The user answers the questions you stopped to ask:\npages"));
    CHECK(back.run.transform([](const auto& run) { return after_stop(run, "pages"); })
              .value_or("")
              .starts_with("The user answers the questions you stopped to ask. The goal "
                           "stands:\ng \"q\"\nTheir answers:\npages"));
    // A record from before decision 017 is still in its start phase.
    const auto old = work_state_from(R"({"run":{"goal":"g"}})");
    CHECK_FALSE(old.run.transform([](const auto& run) { return run.begun; }).value_or(true));
    CHECK_FALSE(old.run.transform([](const auto& run) { return run.asked; }).value_or(true));
    REQUIRE(back.todo.size() == 1);
    CHECK(back.todo.front().text == "t");
    CHECK(back.todo.front().status == tools::TodoStatus::done);
    for (const auto* broken : {"", "{", "[]", R"({"run":{"goal":""}})"}) {
        CHECK_FALSE(work_state_from(broken).run.has_value());
    }
}
