#include "lol/agent/judge.hpp"
#include "lol/app/link.hpp"
#include "lol/config/scrub.hpp"
#include "lol/tools/heavy.hpp"

#include "support/temp_dir.hpp"
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <boost/json/value.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

using namespace lol;
using namespace lol::app;
using namespace std::chrono_literals;
namespace json = boost::json;

namespace {

constexpr std::string_view kKey = "not-a-real-key-of-anyone";

std::string content(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>{in}, {}};
}

bool within(std::chrono::milliseconds limit, const std::function<bool()>& done) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (!done()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(2ms);
    }
    return true;
}

// Nothing is written because its time has come: only what an event forces out.
constexpr Link::Pace kStill{.text = 1h, .state = 1h, .status = 1h, .beat = 1h};
// And here at once.
constexpr Link::Pace kAtOnce{.text = 1ms, .state = 1ms, .status = 1ms, .beat = 1ms};

struct Rig {
    test::TempDir home;
    std::filesystem::path dir = home / "link";
    std::vector<std::string> secrets{std::string{kKey}};
    config::Scrubber scrubber{secrets};
    std::unique_ptr<Link> link; // after them: its thread scrubs to the end

    explicit Rig(Link::Pace pace = kStill) {
        auto opened = Link::open(dir, home.path(), pace);
        REQUIRE(opened.has_value());
        link = std::move(*opened);
        link->scrub_with([this](std::string_view text) { return scrubber.scrub(text); });
    }

    void session(std::int64_t id = 83) const {
        link->session(id,
                      {.main = "p/main",
                       .worker = {"p/worker"},
                       .explore = "p/small",
                       .judge = "p/judge",
                       .plan = "p/main"});
    }

    [[nodiscard]] std::vector<json::object> events() const {
        std::vector<json::object> out;
        std::ifstream in(dir / "events.jsonl");
        for (std::string line; std::getline(in, line);) {
            INFO(line);
            out.push_back(json::parse(line).as_object());
        }
        return out;
    }

    // `t` of every event, in order.
    [[nodiscard]] std::vector<std::string> kinds() const {
        std::vector<std::string> out;
        std::ranges::transform(events(), std::back_inserter(out), [](const auto& e) {
            return std::string{e.at("t").as_string()};
        });
        return out;
    }

    [[nodiscard]] json::object last() const { return events().back(); }

    [[nodiscard]] json::object state() const {
        return json::parse(content(dir / "state.json")).as_object();
    }

    // As a shell on another machine would: `printf … > in`.
    void writes(std::string_view bytes) const {
        const os::Fd in{::open((dir / "in").c_str(), O_WRONLY | O_CLOEXEC)};
        REQUIRE(in);
        while (!bytes.empty()) {
            const auto n = ::write(in.get(), bytes.data(), bytes.size());
            REQUIRE(n > 0);
            bytes.remove_prefix(static_cast<std::size_t>(n));
        }
    }

    [[nodiscard]] Link::Input next() const {
        REQUIRE(within(10s, [this] { return link->waiting(); }));
        return link->take().value_or(Link::Refused{"nothing was there"});
    }

    [[nodiscard]] std::string refused() const {
        const auto input = next();
        const auto* const why = std::get_if<Link::Refused>(&input);
        return why == nullptr ? "it was taken" : why->why;
    }
};

LinkNow working() {
    return {.cwd = "/home/me/shop",
            .model = "p/main",
            .state = RunState::working,
            .goal = "/goal fix the cart",
            .started_at = std::chrono::system_clock::time_point{1766659000s},
            .works = true};
}

mode_t mode_of(const std::filesystem::path& path) {
    struct stat st{};
    REQUIRE(::stat(path.c_str(), &st) == 0);
    return st.st_mode & 0777U;
}

std::string text_of(const json::object& event, std::string_view key) {
    const auto* const value = event.if_contains(key);
    return value == nullptr ? "(none)" : std::string{value->as_string()};
}

} // namespace

// --- a directory it cannot use
// --------------------------------------------------------------------

TEST_CASE("app link: a place it cannot write to is a setup error with a fix", "[app]") {
    const test::TempDir home;
    const auto refused = [&](const std::filesystem::path& dir) {
        const auto opened = Link::open(dir, home.path());
        REQUIRE_FALSE(opened.has_value());
        CHECK(opened.error().exit == Exit::config);
        CHECK(opened.error().fix.contains("unset LOL_LINK"));
        return opened.error().message;
    };
    std::ofstream(home / "file") << "x";
    CHECK(refused(home / "file").contains("file"));
    CHECK(refused("~/link").contains("no shell expanded its ~"));
    CHECK_FALSE(std::filesystem::exists(home / "~"));
    CHECK(refused(home / "file" / "below").contains("LOL_LINK"));
    // A file where the FIFO goes: a line written there would never be read.
    std::filesystem::create_directory(home / "taken");
    std::ofstream(home / "taken" / "in") << "x";
    CHECK(refused(home / "taken").contains("no FIFO"));
    if (::geteuid() != 0) { // root writes anywhere
        std::filesystem::create_directory(home / "closed");
        std::filesystem::permissions(home / "closed", std::filesystem::perms{0500});
        CHECK(refused(home / "closed").contains("events.jsonl"));
        CHECK(std::filesystem::is_empty(home / "closed"));
        // It may add to the file that is there, and not replace the other.
        std::filesystem::permissions(home / "closed", std::filesystem::perms{0700});
        std::ofstream(home / "closed" / "events.jsonl") << "";
        std::filesystem::permissions(home / "closed", std::filesystem::perms{0500});
        CHECK(refused(home / "closed").contains("state.json"));
        std::filesystem::permissions(home / "closed", std::filesystem::perms{0700});
    }
}

TEST_CASE("app link: a directory has one lol at a time, and one after the other", "[app]") {
    Rig rig;
    const auto second = Link::open(rig.dir, rig.home.path());
    REQUIRE_FALSE(second.has_value());
    CHECK(second.error().message.contains("another lol writes there"));
    rig.session();
    rig.link->now(working(), 0s);
    rig.link->bye();
    CHECK(rig.state().at("state").as_string() == "working");
    rig.link.reset();
    // What the first one left: half a line, as a kill leaves it, and a state that is not the next
    // one's.
    std::ofstream(rig.dir / "events.jsonl", std::ios::app) << R"({"t":"text","del)";
    const auto third = Link::open(rig.dir, rig.home.path());
    REQUIRE(third.has_value());
    CHECK_FALSE(std::filesystem::exists(rig.dir / "state.json"));
    const auto all = content(rig.dir / "events.jsonl");
    CHECK(all.contains("\"del\n{\"t\":\"hello\""));
    CHECK(all.starts_with("{\"t\":\"hello\""));
}

TEST_CASE("app link: one whose user did not leave stops where it was", "[app]") {
    Rig rig{kAtOnce};
    rig.session();
    rig.link->now(working(), 0s);
    REQUIRE(within(10s, [&rig] { return std::filesystem::exists(rig.dir / "state.json"); }));
    std::atomic<bool> gone = false;
    std::atomic<int> late = 0;
    rig.link->scrub_with([&](std::string_view text) {
        late += gone ? 1 : 0; // the session that knows the keys is no more
        return std::string{text};
    });
    rig.link->on_text("main", "half a sen");
    rig.link->cut();
    gone = true;
    const auto events = content(rig.dir / "events.jsonl");
    CHECK(events.contains("half a sen"));
    CHECK_FALSE(events.contains("\"bye\""));
    auto stopped = working();
    stopped.state = RunState::idle; // what the end of its session makes of the run
    stopped.works = false;
    rig.link->now(stopped, 0s);
    rig.link->on_text("main", "tence");
    rig.link->ended(RunState::stopped, "", nullptr);
    rig.link->bye();
    std::this_thread::sleep_for(50ms); // many times what may wait
    CHECK(content(rig.dir / "events.jsonl") == events);
    CHECK(rig.state().at("state").as_string() == "working");
    CHECK(late == 0);
}

TEST_CASE("app link: a lol that is taken away leaves the last state it told", "[app]") {
    const Rig rig; // where the second state waits an hour for its turn
    rig.session();
    rig.link->now(working(), 0s);
    REQUIRE(within(10s, [&rig] { return std::filesystem::exists(rig.dir / "state.json"); }));
    auto stopped = working();
    stopped.state = RunState::stopped; // a SIGTERM ends a `lol -p` in order
    stopped.reason = "stopped by SIGTERM";
    stopped.works = false;
    rig.link->now(stopped, 9s);
    rig.link->ended(RunState::stopped, "so far", nullptr);
    rig.link->cut();
    CHECK(text_of(rig.state(), "state") == "stopped");
    CHECK(text_of(rig.state(), "reason") == "stopped by SIGTERM");
    CHECK(rig.kinds().back() == "done");
}

TEST_CASE("app link: its files are its user's alone, and the variable goes to nobody", "[app]") {
    const Rig rig;
    rig.session();
    rig.link->now(working(), 0s);
    rig.link->bye();
    CHECK(mode_of(rig.dir) == 0700);
    for (const auto* const name : {"events.jsonl", "state.json", "in"}) {
        INFO(name);
        CHECK(mode_of(rig.dir / name) == 0600);
    }
    CHECK_FALSE(std::filesystem::exists(rig.dir / "state.json.tmp"));

    // NOLINTBEGIN(concurrency-mt-unsafe): the link's thread reads no variable
    REQUIRE(::setenv("LOL_LINK", "some/where", 1) == 0);
    CHECK(take_link_dir() == "some/where");
    CHECK(std::getenv("LOL_LINK") == nullptr);
    // NOLINTEND(concurrency-mt-unsafe)
    CHECK(take_link_dir().empty());
}

// --- writes that fail later
// -----------------------------------------------------------------------

TEST_CASE("app link: a full disk loses events, not the run", "[app]") {
    if (!std::filesystem::exists("/dev/full")) {
        SKIP("no /dev/full here");
    }
    const test::TempDir home;
    std::filesystem::create_symlink("/dev/full", home / "events.jsonl");
    const auto link = Link::open(home.path(), home.path(), kAtOnce);
    REQUIRE(link.has_value());
    (*link)->session(1, {});
    (*link)->on_text("main", "hello");
    (*link)->now(working(), 0s);
    // The other file still tells.
    CHECK(within(10s, [&] { return std::filesystem::exists(home / "state.json"); }));
    (*link)->bye();
}

TEST_CASE("app link: a state.json that cannot be replaced is tried again", "[app]") {
    const Rig rig{kAtOnce};
    std::filesystem::create_directories(rig.dir / "state.json" / "x"); // no rename goes over it
    rig.session();
    rig.link->now(working(), 0s);
    rig.link->on_notice("still here");
    CHECK(text_of(rig.last(), "text") == "still here");
    std::filesystem::remove_all(rig.dir / "state.json");
    CHECK(within(10s, [&] { return std::filesystem::is_regular_file(rig.dir / "state.json"); }));
}

// --- keys, and what is no text
// ---------------------------------------------------------------------

TEST_CASE("app link: no key reaches a file, however it comes", "[app]") {
    const Rig rig;
    rig.session();
    const std::string key{kKey};
    rig.link->say("use " + key);
    rig.link->on_text("main", "it is " + key);
    provider::ToolCall call{.id = "c1", .name = "bash"};
    call.args["command"] = "curl -H " + key;
    rig.link->on_tool("main", call);
    auto now = working();
    now.goal = "/goal with " + key;
    now.reason = key;
    now.todo = {{.text = key, .pr = key}};
    now.prs = {{.number = 7, .state = "open", .url = "https://x/" + key, .title = key}};
    now.ask = LinkNow::Ask{.questions = {{.q = key, .options = {key, "no"}, .why = key}}};
    rig.link->now(now, 0s);
    rig.link->answered({{.question = key, .answer = key}});
    rig.link->ended(RunState::done, "with " + key, nullptr);
    rig.link->bye();
    CHECK_FALSE(content(rig.dir / "events.jsonl").contains(kKey));
    CHECK_FALSE(content(rig.dir / "state.json").contains(kKey));
    CHECK(rig.kinds().back() == "bye");
}

TEST_CASE("app link: a long argument is cut on a character, and says how long it was", "[app]") {
    const Rig rig;
    std::string text(2047, 'x');
    text += "ü"; // two bytes, the second one past the limit
    text += std::string(5000, 'y');
    provider::ToolCall call{.id = "c1", .name = "edit"};
    call.args["path"] = "a.txt";
    call.args["edits"] = json::array{json::object{{"new", text}}};
    rig.link->on_tool("main", call);
    const auto event = rig.last();
    const auto& args = event.at("args").as_object();
    CHECK(args.at("path").as_string() == "a.txt");
    CHECK(args.at("edits").at(0).at("new").as_string() ==
          std::string(2047, 'x') + "… (7049 bytes)");
    // As long as it may be: whole.
    CHECK(shortened(std::string(2048, 'x'), 2048) == std::string(2048, 'x'));
    // A pasted log as a line, and as a goal, which is written every second.
    rig.link->say(std::string(20'000, 'z'));
    CHECK(text_of(rig.last(), "text") == std::string(16'384, 'z') + "… (20000 bytes)");
}

TEST_CASE("app link: bytes that are no text do not make a line that is no JSON", "[app]") {
    const Rig rig;
    rig.link->on_text("main", "a\xFF");
    rig.link->say("b\xC3");
    const auto events = rig.events(); // every line parses
    CHECK(text_of(events.back(), "text") == "b\uFFFD");
}

// --- the events
// -----------------------------------------------------------------------------------

TEST_CASE("app link: text is gathered per agent, and stands before what that agent does next",
          "[app]") {
    const Rig rig;
    for (const std::string_view delta : {"I ", "look ", "at it"}) {
        rig.link->on_text("main", delta);
        rig.link->on_text("worker:src", "w");
    }
    CHECK(rig.kinds() == std::vector<std::string>{"hello"}); // nothing is due
    rig.link->on_tool("main", {.id = "c1", .name = "read"});
    CHECK(rig.kinds() == std::vector<std::string>{"hello", "text", "tool"});
    CHECK(text_of(rig.events()[1], "delta") == "I look at it");
    CHECK(text_of(rig.events()[1], "agent") == "main");
    rig.link->on_text("main", "void");
    rig.link->on_restart("main");                    // its text is void: it cannot come after
    rig.link->ended(RunState::stopped, "", nullptr); // everybody's
    CHECK(rig.kinds() == std::vector<std::string>{
                             "hello", "text", "tool", "text", "restart", "text", "status", "done"});
    CHECK(text_of(rig.events()[5], "delta") == "www");
    for (const auto& event : rig.events()) {
        CHECK(event.at("at").as_int64() > 1'700'000'000'000);
    }
}

TEST_CASE("app link: text that streams is written while it does", "[app]") {
    const Rig rig{{.text = 20ms, .state = 1h, .status = 1h, .beat = 1h}};
    rig.link->on_text("main", "one");
    CHECK(within(10s, [&] { return rig.kinds().back() == "text"; }));
    rig.link->on_text("main", "two");
    CHECK(within(10s, [&] { return text_of(rig.last(), "delta") == "two"; }));
}

TEST_CASE("app link: main's command that waits for a heavy slot is told in a notice", "[app]") {
    const Rig rig;
    rig.session();
    const auto before = rig.events().size();
    const tools::HeavyWait wait{.holder = "bin/check", .repo = "/home/me/api", .ahead = 0};
    rig.link->on_queue("worker:a", "make lint", wait, true);
    CHECK(rig.events().size() == before); // main's voice only, as on the screen
    rig.link->on_queue("main", "make test", wait, true);
    CHECK(text_of(rig.last(), "t") == "notice");
    CHECK(text_of(rig.last(), "text") ==
          "`make test` waits for a heavy slot: `bin/check` in api has it");
    rig.link->on_queue("main", "make test", wait, false);
    CHECK(rig.events().size() == before + 1);
}

TEST_CASE("app link: a run is told in order, each thing when it changed", "[app]") {
    const Rig rig;
    rig.session();
    rig.link->now({}, 0s);
    rig.link->say("/goal fix the cart");
    auto now = working();
    rig.link->now(now, 0s);
    now.todo = {{.text = "find it", .status = tools::TodoStatus::in_progress, .pr = "Fix cart"},
                {.text = "say so"}};
    rig.link->now(now, 1s);
    rig.link->now(now, 2s); // the same, and later: nothing to tell
    now.state = RunState::asking;
    now.reason = "1 pick";
    now.ask =
        LinkNow::Ask{.questions = {{.q = "Which?", .options = {"a", "b"}, .why = "it matters"}},
                     .until = std::chrono::system_clock::time_point{1766660000000ms}};
    rig.link->now(now, 3s);
    now.ask->until = std::chrono::system_clock::time_point{1766660005000ms};
    rig.link->now(now, 4s); // it waits longer: no other question
    now.ask.reset();
    now.state = RunState::working;
    now.reason.clear();
    rig.link->now(now, 5s);
    rig.link->answered({{.question = "Which?", .answer = "b", .by_user = true}});
    now.prs = {{.number = 7, .state = "open", .repo = {}, .url = {}, .title = "Fix cart"}};
    rig.link->now(now, 6s);
    agent::Verdict verdict;
    verdict.met = true;
    rig.link->on_judge(verdict);
    ui::Report measured;
    measured.elapsed = 6s;
    measured.tokens = 1200;
    measured.prs = now.prs;
    rig.link->ended(RunState::done, "Fixed.", &measured);
    now.state = RunState::done;
    now.works = false;
    rig.link->now(now, 6s);
    rig.link->bye();
    rig.link->on_notice("nobody hears that");
    CHECK(rig.kinds() == std::vector<std::string>{"hello",
                                                  "session",
                                                  "state",
                                                  "say",
                                                  "state",
                                                  "todo",
                                                  "state",
                                                  "ask",
                                                  "state",
                                                  "answered",
                                                  "prs",
                                                  "judge",
                                                  "status",
                                                  "done",
                                                  "state",
                                                  "bye"});
    const auto events = rig.events();
    CHECK(events[0].at("v").as_int64() == 1);
    CHECK(text_of(events[0], "cwd") == rig.home.path().string());
    CHECK(text_of(events[1], "id") == "83");
    CHECK(text_of(events[2], "state") == "idle");
    CHECK(json::serialize(events[5].at("items")) ==
          R"([{"text":"find it","state":"in_progress","pr":"Fix cart"},)"
          R"({"text":"say so","state":"pending"}])");
    CHECK(text_of(events[6], "reason") == "1 pick");
    CHECK(json::serialize(events[7].at("questions")) ==
          R"([{"q":"Which?","options":["a","b"],"why":"it matters"}])");
    CHECK(events[7].at("until").as_int64() == 1766660000000);
    CHECK_FALSE(events[8].contains("reason"));
    CHECK(json::serialize(events[9].at("answers")) ==
          R"([{"q":"Which?","answer":"b","by_user":true}])");
    CHECK(json::serialize(events[10].at("prs")) ==
          R"([{"number":7,"state":"open","title":"Fix cart"}])");
    CHECK(text_of(events[13], "state") == "done");
    CHECK(text_of(events[13], "report") == "Fixed.");
    CHECK(events[13].at("measured").at("tokens").as_int64() == 1200);
    CHECK_FALSE(events[13].contains("exit"));
}

TEST_CASE("app link: each session is told of anew", "[app]") {
    const Rig rig;
    rig.session(1);
    auto now = working();
    now.todo = {{.text = "old"}};
    rig.link->now(now, 9s);
    rig.session(2); // `/clear`
    rig.link->now({.cwd = "/home/me/shop", .model = "p/main"}, 0s);
    rig.link->bye();
    CHECK(rig.kinds() ==
          std::vector<std::string>{"hello", "session", "state", "todo", "session", "state", "bye"});
    CHECK(text_of(rig.state(), "session") == "2");
    CHECK(text_of(rig.state(), "state") == "idle");
}

TEST_CASE("app link: a run's numbers come while they change", "[app]") {
    const Rig rig{{.text = 1h, .state = 1h, .status = 5ms, .beat = 1h}};
    rig.session();
    auto now = working();
    now.numbers.tokens = 10;
    rig.link->now(now, 1s);
    CHECK(within(10s, [&] { return rig.kinds().back() == "status"; }));
    CHECK(rig.last().at("tokens").as_int64() == 10);
    now.works = false; // it is over: what an idle lol spends is no run's
    now.numbers.tokens = 11;
    rig.link->now(now, 1s);
    std::this_thread::sleep_for(50ms);
    CHECK(rig.last().at("tokens").as_int64() == 10);
}

// --- state.json ----------------------------------------------------------------------------------

TEST_CASE("app link: state.json says it all at a glance", "[app]") {
    const Rig rig;
    rig.session();
    auto now = working();
    now.goal += std::string(3000, 'x');
    now.reason = "why";
    now.prs = {{.number = 7, .state = "merged", .repo = "o/r", .url = "https://x/7"}};
    now.numbers = {.tokens = 2'400'000,
                   .tokens_subs = 5,
                   .cost_usd = 3.5,
                   .cost_estimated = true,
                   .eta_s = 600,
                   .eta_range_s = 120,
                   .prs_merged = 1,
                   .prs_opened = 1,
                   .done_items = 3,
                   .total_items = 7};
    now.ask = LinkNow::Ask{.questions = {{.q = "Which?", .options = {"a", "b"}}}, .until = {}};
    rig.link->now(now, 900s);
    rig.link->bye();
    auto state = rig.state();
    CHECK(state.at("pid").as_int64() == ::getpid());
    CHECK(state.at("changed_at").as_int64() > 1'700'000'000);
    CHECK(text_of(state, "goal").ends_with("… (3018 bytes)"));
    for (const auto* const own : {"pid", "changed_at", "goal", "lol"}) {
        state.stable_erase(state.find(own));
    }
    CHECK(json::serialize(state) ==
          R"({"v":1,"session":"83","cwd":"/home/me/shop","model":"p/main","state":"working",)"
          R"("reason":"why","started_at":1766659000,"elapsed_s":900,"eta_s":600,)"
          R"("eta_range_s":120,"progress":[3,7],"prs":[{"number":7,"state":"merged",)"
          R"("repo":"o/r","url":"https://x/7"}],"tokens":2400000,"cost_usd":3.5E0,)"
          R"("cost_estimated":true,"ask":{"questions":[{"q":"Which?","options":["a","b"]}],)"
          R"("until":null}})");

    const Rig bare;
    bare.session();
    bare.link->now({}, 0s);
    bare.link->bye();
    for (const auto* const unknown : {"eta_s", "eta_range_s", "cost_usd"}) {
        INFO(unknown);
        CHECK(bare.state().at(unknown).is_null());
    }
    for (const auto* const none : {"reason", "goal", "started_at", "cost_estimated", "ask"}) {
        INFO(none);
        CHECK_FALSE(bare.state().contains(none));
    }
}

TEST_CASE("app link: a question that lol does not stay for has the command that answers it",
          "[app]") {
    const Rig rig;
    rig.session();
    auto now = working();
    now.state = RunState::blocked;
    now.works = false;
    now.ask = LinkNow::Ask{.questions = {{.q = "Which?", .options = {"a", "b"}}},
                           .until = {},
                           .go_on = "lol -p --resume=id:83 -- '<answers>' " + std::string{kKey}};
    rig.link->now(now, 9s);
    const auto told = rig.last();
    CHECK(text_of(told, "t") == "ask");
    CHECK(told.at("until").is_null());
    CHECK(text_of(told, "continue").starts_with("lol -p --resume=id:83 -- '<answers>'"));
    rig.link->bye();
    const auto state = rig.state();
    CHECK(text_of(state.at("ask").as_object(), "continue") == text_of(told, "continue"));
    CHECK_FALSE(content(rig.dir / "state.json").contains(kKey));
    CHECK_FALSE(content(rig.dir / "events.jsonl").contains(kKey));
}

TEST_CASE("app link: a reader finds state.json whole at any moment", "[app][concurrency]") {
    const Rig rig{kAtOnce};
    rig.session();
    rig.link->now(working(), 0s);
    REQUIRE(within(10s, [&] { return std::filesystem::exists(rig.dir / "state.json"); }));
    const std::jthread writer([&](const std::stop_token& stop) {
        for (int i = 0; !stop.stop_requested(); ++i) {
            auto now = working();
            now.numbers.tokens = i;
            now.prs.resize(static_cast<std::size_t>(i % 50)); // longer and shorter
            rig.link->now(now, std::chrono::seconds{i});
        }
    });
    for (int i = 0; i < 2000; ++i) {
        boost::system::error_code failed;
        const auto read = json::parse(content(rig.dir / "state.json"), failed);
        REQUIRE_FALSE(failed);
        REQUIRE(read.as_object().contains("progress"));
    }
}

TEST_CASE("app link: state.json waits its turn, and a run that is quiet is seen to live", "[app]") {
    // Longer than any machine is up: the first one does not wait for it.
    constexpr std::chrono::years kLong{10};
    const Rig slow{{.text = 1h, .state = kLong, .status = 1h, .beat = kLong}};
    slow.session();
    slow.link->now(working(), 0s);
    REQUIRE(within(10s, [&] { return std::filesystem::exists(slow.dir / "state.json"); }));
    auto now = working();
    now.state = RunState::parked;
    slow.link->now(now, 1s);
    std::this_thread::sleep_for(50ms);
    CHECK(text_of(slow.state(), "state") == "working"); // the second one in time

    const Rig quiet{{.text = 1h, .state = 1h, .status = 1h, .beat = 5ms}};
    quiet.session();
    quiet.link->now(working(), 1s);
    REQUIRE(within(10s, [&] { return std::filesystem::exists(quiet.dir / "state.json"); }));
    quiet.link->now(working(), 77s); // only the time went on
    CHECK(within(10s, [&] { return quiet.state().at("elapsed_s").as_int64() == 77; }));
}

// --- `in` ----------------------------------------------------------------------------------------

TEST_CASE("app link: a line of `in` that is none of its three is told and skipped", "[app]") {
    const Rig rig;
    for (const std::string_view bad : {R"({"t":"line")",
                                       "[]",
                                       "\"esc\"",
                                       "{}",
                                       R"({"t":7})",
                                       R"({"t":"quit"})",
                                       R"({"t":"line"})",
                                       R"({"t":"line","text":7})",
                                       R"({"t":"answer"})",
                                       R"({"t":"answer","picks":0})",
                                       R"({"t":"answer","picks":[-1]})",
                                       R"({"t":"answer","picks":[0.5]})",
                                       R"({"t":"answer","picks":["a"]})",
                                       "{\"t\":\"line\",\"text\":\"\xFF\"}"}) {
        INFO(bad);
        rig.writes(std::string{bad} + "\n");
        CHECK(rig.refused().starts_with("a line of `in` is no `line`, `esc` or `answer`: "));
    }
    rig.writes("\n  \r\n{\"t\":\"esc\"}\n"); // blank ones are nothing
    CHECK(std::holds_alternative<Link::Esc>(rig.next()));
    CHECK_FALSE(rig.link->take().has_value());
}

TEST_CASE("app link: a refused line is quoted without a part of a key", "[app]") {
    // Failure first: it was cut at 80 bytes as it came, and scrubbed when it was told.
    const Rig rig;
    for (std::size_t at = 0; at <= kKey.size(); at += 3) {
        std::string line = R"({"t":"quit","of":")" + std::string(at, '.');
        while (line.size() < 200) {
            line += std::format("/{}", kKey);
        }
        rig.writes(line + "\"}\n");
        const auto why = rig.refused();
        INFO(why);
        CHECK(why.starts_with(R"(a line of `in` is no `line`, `esc` or `answer`: {"t":"quit")"));
        for (std::size_t i = 0; i + 4 <= kKey.size(); i += 4) {
            CHECK_FALSE(why.contains(kKey.substr(i, 4)));
        }
    }
}

TEST_CASE("app link: a line over 1 MiB is refused, the next one is taken", "[app]") {
    const Rig rig;
    const std::string start = R"({"t":"line","text":")";
    const std::string most((1024UZ * 1024) - start.size() - 2, 'x');
    rig.writes(start + most + "\"}\n"); // alone: a writer of more waits until it is taken
    const auto taken = rig.next();
    rig.writes(start + most + "x\"}\n" + start + "after\"}\n");
    CHECK(std::get<Link::Line>(taken).text == most);
    CHECK(rig.refused() == "a line of `in` is over 1024 KiB: skipped");
    CHECK(std::get<Link::Line>(rig.next()).text == "after");
}

TEST_CASE("app link: a writer waits while nobody takes what it wrote", "[app]") {
    const Rig rig;
    const os::Fd in{::open((rig.dir / "in").c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC)};
    REQUIRE(in);
    const std::string padding(400, 'x'); // a line below any PIPE_BUF: written whole or not at all
    std::size_t written = 0;
    // Until it is full and stays so: the link's own thread had its time to read on.
    for (int full = 0; full < 20 && written < 5000;) {
        const auto line = std::format(R"({{"t":"line","text":"{} {}"}})", written, padding) + "\n";
        if (::write(in.get(), line.data(), line.size()) == std::ssize(line)) {
            ++written;
            full = 0;
        } else {
            ++full;
            std::this_thread::sleep_for(5ms);
        }
    }
    CHECK(written < 1000); // what a pipe holds, a few times: not all that somebody may send
    for (std::size_t i = 0; i < written; ++i) {
        INFO(i);
        REQUIRE(std::get<Link::Line>(rig.next()).text.starts_with(std::format("{} x", i)));
    }
    CHECK_FALSE(rig.link->take().has_value());
}

TEST_CASE("app link: writers come and go, and a line may come in pieces", "[app]") {
    const Rig rig;
    rig.writes(R"({"t":"li)");
    rig.writes("ne\",\"text\":\"two\\nrows\"}\n{\"t\":\"answer\",\"picks\":[0,2],\"more\":1}\n");
    CHECK(std::get<Link::Line>(rig.next()).text == "two\nrows");
    CHECK(std::get<Link::Answer>(rig.next()).picks == std::vector<std::size_t>{0, 2});
    pollfd ready{.fd = rig.link->waiting_fd(), .events = POLLIN, .revents = 0};
    CHECK(::poll(&ready, 1, 0) == 0); // nothing is left
    rig.writes("{\"t\":\"esc\"}\n");
    CHECK(::poll(&ready, 1, 10'000) == 1);
    CHECK(std::holds_alternative<Link::Esc>(rig.next()));
}

TEST_CASE("app link: a host without a prompt is called for what waits, until it lets go",
          "[app][concurrency]") {
    const Rig rig;
    rig.session();
    rig.writes("{\"t\":\"esc\"}\n");
    REQUIRE(within(10s, [&rig] { return rig.link->waiting(); })); // before anybody hears
    std::atomic<int> calls = 0;
    std::atomic<int> taken = 0;
    std::atomic<bool> room = false;
    rig.link->on_waiting([&] {
        ++calls;
        while (room && rig.link->take()) {
            ++taken;
        }
    });
    REQUIRE(within(10s, [&] { return calls > 0; }));
    CHECK(taken == 0);
    CHECK(rig.link->waiting()); // it had no room, so the line stays, and the FIFO fills behind it
    room = true;
    rig.link->now(working(), 0s); // the thread wakes for what it has to write, and asks again
    CHECK(within(10s, [&] { return taken == 1; }));
    rig.writes(R"({"t":"line","text":"more"})"
               "\n");
    CHECK(within(10s, [&] { return taken == 2; }));

    rig.link->on_waiting({});
    const int before = calls;
    rig.writes("{\"t\":\"esc\"}\n");
    REQUIRE(within(10s, [&rig] { return rig.link->waiting(); }));
    std::this_thread::sleep_for(50ms); // many times what a call takes
    CHECK(calls == before);
    CHECK(taken == 2);
}
