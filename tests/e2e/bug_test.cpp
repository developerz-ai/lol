// `lol bug` and `/bug` through the real binary: what is private never reaches the file or the
// link, a broken setup still gives a report, and nothing goes over the network.
#include "lol/app/unfinished.hpp"
#include "lol/provider/message.hpp"
#include "lol/provider/probe.hpp"
#include "lol/store/db.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/sessions.hpp"

#include "../support/fake_key.hpp" // shared with the unit tests
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/scripted_model.hpp"
#include <sys/stat.h>

#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol;
using namespace lol::e2e;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

constexpr std::string_view kKey = "acme-live-key-0123456789";

// What must never be in a report, whatever holds it.
const std::vector<std::string> kPrivate{
    std::string{kKey},
    "acme",          // the provider's name, host, repo, branch, tool and MCP server
    "intern.test",   // the host
    "wrap the gift", // the prompt
    "a gift box",    // the model's text
    "kubectl",       // the command
    "pod-7f",        // its output
    "/home/",
    "jane",
};

void write(const fs::path& path, std::string_view text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// A lol nobody can reach: the proxy is dead and so is the provider.
struct Bench {
    FixtureRepo repo;
    LolWorld world{"http://127.0.0.1:9"};

    Bench() : repo(make_repo()) {}

    static FixtureRepo make_repo() {
        auto made = FixtureRepo::create("calc", {.with_origin = false});
        REQUIRE(made.has_value());
        return std::move(*made);
    }

    [[nodiscard]] fs::path lol_dir() const { return world.home() / ".lol"; }

    [[nodiscard]] std::vector<fs::path> reports() const {
        std::vector<fs::path> out;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(lol_dir() / "reports", ec)) {
            out.push_back(e.path());
        }
        return out;
    }

    // `lol bug text`, which must succeed.
    [[nodiscard]] Captured bug(std::vector<std::string> text = {}) const {
        text.insert(text.begin(), "bug");
        auto ran = world.run(repo.root(), std::move(text));
        REQUIRE(ran.has_value());
        INFO(show(*ran));
        REQUIRE(ran->exit.code == 0);
        return std::move(*ran);
    }

    // The only report there is.
    [[nodiscard]] std::string only() const {
        const auto all = reports();
        REQUIRE(all.size() == 1);
        return slurp(all.front());
    }
};

void check_private(std::string_view text) {
    INFO(text);
    for (const auto& hidden : kPrivate) {
        INFO("must not be there: " << hidden);
        CHECK_FALSE(text.contains(hidden));
    }
}

// sessions.run_json of a run with this goal.
std::string unfinished(std::string goal) {
    app::WorkState work;
    work.run.emplace().goal = std::move(goal);
    return app::to_json(work);
}

// A session of `repo` as a lol leaves it: one bash call and its output, then the model's words.
void seed_session(const Bench& b, std::string_view status) {
    auto db = store::Db::open(b.lol_dir() / "lol.db");
    REQUIRE(db.has_value());
    const auto now = std::chrono::system_clock::now();
    const auto made = store::sessions::create(*db,
                                              {.cwd = b.repo.root().string(),
                                               .repo_root = b.repo.root().string(),
                                               .branch = "acme-launch",
                                               .title = "wrap the gift",
                                               .model = "acme-router/claude-opus-5-5"},
                                              now);
    REQUIRE(made.has_value());
    const auto add = [&](const provider::Message& m) {
        REQUIRE(
            store::messages::append(*db,
                                    made->id,
                                    {.role = std::string{provider::to_string(m.role)},
                                     .content_json = boost::json::serialize(provider::to_json(m))},
                                    now)
                .has_value());
    };
    add({.role = provider::Role::user, .parts = {provider::Text{"wrap the gift"}}});
    add({.role = provider::Role::assistant,
         .parts = {provider::ToolCall{.id = "1",
                                      .name = "bash",
                                      .args = {{"command", "kubectl get pods -n acme"}}},
                   provider::ToolCall{.id = "2", .name = "acme_deploy"}},
         .stop = provider::StopReason::tool_use});
    add({.role = provider::Role::tool,
         .parts = {provider::ToolResult{
                       .call_id = "1", .content = "exit=3 (140 ms)\npod-7f", .is_error = true},
                   provider::ToolResult{.call_id = "2", .content = "/home/user"}}});
    add({.role = provider::Role::assistant, .parts = {provider::Text{"a gift box"}}});
    REQUIRE(store::sessions::set_run(*db, made->id, unfinished("wrap the gift")).has_value());
    REQUIRE(store::sessions::set_status(*db, made->id, status).has_value());
    REQUIRE(store::kv::set(*db,
                           provider::probe_cache_key("acme-router", "https://intern.test"),
                           R"({"anthropic":true,"openai_chat":true,"openai_responses":false})")
                .has_value());
}

void seed_private(const Bench& b) {
    write(b.lol_dir() / "config.toml",
          std::format("[acme-router]\nurl = \"https://intern.test\"\nkey = \"{}\"\n", kKey));
    write(b.lol_dir() / "logs" / "lol.log",
          "2026-12-16T08:01:46.123 4242 info repl: run starts\n"
          "2026-12-16T08:01:47.123 4242 warn gate check: git: fatal: acme-launch\n"
          "/home/user/acme: kubectl\n"
          "2026-12-16T08:01:48.123 4242 info reaped group 9 left by pid 8: kubectl -n acme\n"
          "2026-12-16T08:01:49.123 4242 warn listing acme-router: acme-router/x: 503 intern.test\n"
          "2026-12-16T08:01:50.123 4242 info a line of /home/user no version of lol wrote\n");
    seed_session(b, "stopped: acme-router/claude-opus-5-5: 429 hello jane");
}

} // namespace

TEST_CASE("e2e: a bug report holds nothing private, and what helps", "[e2e]") {
    const Bench b;
    seed_private(b);
    const auto ran = b.bug({"it", "hangs", "in", "/home/user/x", "with", std::string{kKey}});
    const auto report = b.only();
    check_private(report);
    CHECK_FALSE(report.contains(b.world.home().string()));
    CHECK_FALSE(report.contains(b.repo.root().string()));
    // The path that lol prints is the user's own, on their screen; the rest goes to GitHub.
    check_private(ran.out.substr(ran.out.find('\n')));

    INFO(report);
    for (const std::string_view wanted : {
             "it hangs in ~/x with «redacted»",
             "ended: stopped … HTTP 429 … (exit 1 or 2)",
             "turns: 2, the last one ended with end_turn",
             "bash  exit 3  140 ms",
             "…  ok",
             "main: claude-opus-5-5 (anthropic)",
             "config.toml: ok",
             "lol.db: ok",
             "2026-12-16T08:01:46.123 4242 info repl: run starts",
             "## The last error\n\n```\n2026-12-16T08:01:49.123 4242 warn listing … HTTP 503 …",
         }) {
        INFO(wanted);
        CHECK(report.contains(wanted));
    }
    CHECK(report.contains("https://github.com/developerz-ai/lol/issues/"
                          "new?template=bug.yml&title=it%20hangs"));
    CHECK(ran.out.contains("issues are public"));
    struct stat st{};
    REQUIRE(::stat(b.reports().front().c_str(), &st) == 0);
    CHECK((st.st_mode & 0777U) == 0600U);
}

TEST_CASE("e2e: lol bug sends nothing, to a provider or through a proxy", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    auto net = FakeProvider::start(model.responder());
    REQUIRE(net.has_value());
    Bench b;
    seed_private(b);
    const auto url = (*net)->base_url();
    for (const auto* name : {"ANTHROPIC_BASE_URL", "HTTPS_PROXY", "HTTP_PROXY", "ALL_PROXY"}) {
        b.world.set(std::format("{}={}", name, url));
    }
    b.world.set("NO_PROXY=");
    (void)b.bug({"it hangs"});
    CHECK((*net)->requests().empty());
}

TEST_CASE("e2e: a key split by an escape code is still taken out of the text", "[e2e]") {
    const Bench b;
    seed_private(b);
    (void)b.bug({"key acme-live-\x1b[1mkey-0123456789 here"});
    CHECK_FALSE(b.only().contains("key-0123456789"));
}

TEST_CASE("e2e: a key with a tab in it is taken out of the text", "[e2e]") {
    // Failure first: the tab was four spaces before a key was looked for.
    Bench b;
    b.world.set("ANTHROPIC_API_KEY=one-1111-of-it\ttwo-2222-of-it");
    (void)b.bug({"key one-1111-of-it\ttwo-2222-of-it here"});
    CHECK_FALSE(lol::test::holds_part_of_wide(b.only()));
}

TEST_CASE("e2e: lol bug works in a home that never saw lol", "[e2e]") {
    Bench b;
    b.world.set("ANTHROPIC_API_KEY=");
    (void)b.bug();
    const auto report = b.only();
    CHECK(report.contains("config.toml: none · providers: 0"));
    CHECK(report.contains("lol.db: none yet"));
    CHECK_FALSE(fs::exists(b.lol_dir() / "lol.db")); // looking creates nothing
}

TEST_CASE("e2e: lol bug with a config.toml that does not parse shows none of it", "[e2e]") {
    const Bench b;
    seed_private(b);
    write(b.lol_dir() / "config.toml",
          std::format("[acme-router\nurl = https://intern.test\nkey = \"{}\" # jane\n", kKey));
    (void)b.bug({"the key is", std::string{kKey}});
    const auto report = b.only();
    check_private(report);
    CHECK(report.contains("config.toml: does not parse"));
    CHECK(report.contains("bash  exit 3"));
}

TEST_CASE("e2e: with a config.toml that does not parse, a $VAR key is still taken out", "[e2e]") {
    Bench b;
    constexpr std::string_view kPlain = "plainvalue0123456789xyz"; // no key shape
    b.world.set(std::format("ACME_ROUTER_KEY={}", kPlain));
    write(b.lol_dir() / "config.toml", "[acme-router\nkey = \"$ACME_ROUTER_KEY\"\n");
    const auto ran = b.bug({"it failed with", std::string{kPlain}});
    CHECK_FALSE(b.only().contains(kPlain));
    CHECK_FALSE(ran.out.contains(kPlain)); // the link too
}

TEST_CASE("e2e: a home path at the end of a sentence is taken out", "[e2e]") {
    const Bench b;
    const auto home = b.world.home().string();
    const auto ran = b.bug({"it crashed in", home + ".", "[" + home + "]"});
    CHECK_FALSE(b.only().contains(home));
    // The screen names the report's own path; the link must not have the home in it.
    auto link = ran.out.substr(ran.out.find("new issue: "));
    link = link.substr(0, link.find('\n'));
    std::string encoded;
    for (const char c : home) {
        encoded += c == '/' ? std::string{"%2F"} : std::string(1, c);
    }
    CHECK_FALSE(link.contains(encoded));
    CHECK(link.contains("~."));
}

TEST_CASE("e2e: lol bug says that a key cannot be read, not which", "[e2e]") {
    const Bench b;
    write(b.lol_dir() / "config.toml",
          "[acme-router]\nurl = \"https://intern.test\"\nkey = \"$ACME_UNSET\"\n");
    (void)b.bug();
    CHECK(b.only().contains("keys that cannot be read: 1"));
    CHECK_FALSE(b.only().contains("ACME"));
}

TEST_CASE("e2e: lol bug with a damaged or a locked lol.db still reports", "[e2e]") {
    const Bench b;
    seed_private(b);
    SECTION("damaged") {
        fs::remove(b.lol_dir() / "lol.db-wal");
        fs::remove(b.lol_dir() / "lol.db-shm");
        write(b.lol_dir() / "lol.db", std::string(8192, 'x'));
        (void)b.bug();
        CHECK(b.only().contains("lol.db: damaged"));
    }
    SECTION("locked") {
        auto holder = store::Db::open(b.lol_dir() / "lol.db");
        REQUIRE(holder.has_value());
        REQUIRE(holder
                    ->exec("PRAGMA locking_mode = EXCLUSIVE; BEGIN EXCLUSIVE;"
                           "CREATE TABLE held (x); COMMIT; SELECT * FROM held")
                    .has_value());
        (void)b.bug();
        CHECK(b.only().contains("lol.db: busy"));
    }
    CHECK(b.only().contains("repl: run starts"));
    check_private(b.only());
}

TEST_CASE("e2e: lol bug on a full disk prints the report instead", "[e2e]") {
    const Bench b;
    seed_private(b);
    // No file may grow: every write to one fails, as on a full disk; stdout is a pipe.
    auto env = b.world.env();
    const auto ran = run_capture({"/bin/sh",
                                  "-c",
                                  "trap '' XFSZ; ulimit -f 0; exec \"$0\" bug it hangs",
                                  lol_binary().string()},
                                 b.repo.root(),
                                 std::move(env));
    REQUIRE(ran.has_value());
    INFO(show(*ran));
    CHECK(ran->exit.code == 0);
    CHECK(ran->out.contains("could not be saved"));
    CHECK(ran->out.contains("bash  exit 3  140 ms"));
    CHECK(b.reports().empty());
    check_private(ran->out);
}

TEST_CASE("e2e: lol bug without a home still reports", "[e2e]") {
    Bench b;
    b.world.set("HOME=");
    const auto ran = b.bug({"no home"});
    CHECK(ran.out.contains("no HOME"));
    CHECK(ran.out.contains("issues/new?template=bug.yml&title=no%20home"));
}

TEST_CASE("e2e: a long text leaves a link GitHub takes; the file has it all", "[e2e]") {
    const Bench b;
    const auto ran = b.bug({std::string(6000, '/') + "END"});
    const auto link = ran.out.substr(ran.out.find("https://github.com"));
    CHECK(link.substr(0, link.find('\n')).size() < 8000);
    CHECK(b.only().contains("/END"));
}

TEST_CASE("e2e: /bug writes a report while a run works and asks no model", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    model.judge({ScriptedModel::met()});
    const Gate gate{"", "step"};
    model.main({{Call{"t0", "bash", gate.bash()}}, {Say{report("done at last")}}});
    Repl repl{model};
    const Gate here{repl.root(), "step"};
    repl.start({"/goal wrap the gift"});
    REQUIRE(repl.reaches(here));
    repl.mark();
    repl.type("/bug the pane flickers");
    CHECK(repl.shows("lol sends nothing itself"));
    // A long link would be cut into rows: the screen gets one that fits.
    CHECK(repl.shows("the link at the top of the file has your text filled in"));
    here.open();
    CHECK(repl.shows("judge: met"));
    CHECK(repl.quit());
    CHECK(repl.asked_with("flickers") == 0);
    const fs::directory_iterator reports(repl.world().home() / ".lol" / "reports");
    REQUIRE(reports != fs::directory_iterator{});
    const auto report = slurp(reports->path());
    INFO(report);
    CHECK(report.contains("the pane flickers"));
    CHECK(report.contains("ended: still working"));
    CHECK(report.contains("- judge: claude-e2e-1 ("));
    CHECK_FALSE(report.contains("gift"));
}

TEST_CASE("e2e: what /bug says wraps between two words", "[e2e]") {
    const auto provider = FakeProvider::start(ScriptedModel{"claude-e2e-1"}.responder());
    REQUIRE(provider.has_value());
    const auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const LolWorld world{(*provider)->base_url()};
    constexpr int kCols = 90; // the last column is inside `commands`
    auto lol = world.start(repo->root(), {}, /*pty=*/true, kCols);
    REQUIRE(lol.has_value());
    REQUIRE(lol->wait_for_output("❯", 60s, 2));
    REQUIRE(lol->write("/bug the pane flickers\r"));
    const bool told = lol->wait_for_output("lol sends nothing itself", 60s);
    const auto exit = quit(*lol);
    INFO(lol->out());
    REQUIRE(told);
    REQUIRE(exit.has_value());
    ui::test::Vt terminal{static_cast<std::size_t>(kTerminalRows), kCols};
    terminal.feed(lol->out());
    CHECK(terminal.seen().contains("commands or names. Look through it first"));
}

TEST_CASE("e2e: after a crash the REPL offers /bug once, and the report has that run", "[e2e]") {
    ScriptedModel model{"claude-e2e-1"};
    Repl repl{model};
    const auto hint = "lol stopped unexpectedly last time: /bug makes a report";
    {
        // The session a killed lol leaves behind.
        auto db = store::Db::open(repl.world().home() / ".lol" / "lol.db");
        REQUIRE(db.has_value());
        const auto made = store::sessions::create(*db,
                                                  {.cwd = repl.root().string(),
                                                   .repo_root = repl.root().string(),
                                                   .model = "x/claude-e2e-1"},
                                                  std::chrono::system_clock::now());
        REQUIRE(made.has_value());
        REQUIRE(store::sessions::set_run(*db, made->id, unfinished("g")).has_value());
    }
    repl.start();
    CHECK(repl.shows(hint));
    repl.type("/bug");
    CHECK(repl.shows("lol sends nothing itself"));
    CHECK(repl.quit());
    const fs::directory_iterator reports(repl.world().home() / ".lol" / "reports");
    REQUIRE(reports != fs::directory_iterator{});
    CHECK(slurp(reports->path()).contains("ended: cut off"));

    repl.start();
    CHECK(repl.quit());
    CHECK_FALSE(repl.since().contains(hint));
}
