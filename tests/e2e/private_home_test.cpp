// ~/.lol holds keys and transcripts: whatever starts lol first, and whatever the umask, only its
// owner can enter it. What lol saves in a repo's scratch is for the owner alone too.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/scripted_model.hpp"
#include <sys/stat.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <vector>

using namespace lol::e2e;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

mode_t mode_of(const fs::path& p) {
    struct stat st{};
    INFO(p.string());
    REQUIRE(::stat(p.c_str(), &st) == 0);
    return st.st_mode & 0777;
}

struct Rig {
    ScriptedModel model;
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;
};

// A run whose one command prints more than a tool result holds, so its log goes to the scratch,
// and makes a file of its own.
Rig rig() {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{Call{"t0", "bash", R"({"command":"seq 1 60000; : > made"})"}},
                {Say{"Changed: nothing.\nVerified: nothing to run.\nDeferred: nothing.\nNext: "
                     "nothing."}}});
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

// `lol args...` as a shell with this umask starts it. No arguments = the REPL, on a terminal.
void start_lol(const Rig& r, int umask, std::vector<std::string> args) {
    const bool repl = args.empty();
    const bool init = !repl && args.front() == "init";
    args.insert(args.begin(),
                {"/bin/sh",
                 "-c",
                 std::format("umask {:04o}; exec \"$0\" \"$@\"", umask),
                 lol_binary().string()});
    auto lol = Child::spawn(SpawnOptions{.argv = std::move(args),
                                         .cwd = r.repo.root(),
                                         .env = r.world.env(repl),
                                         .stdin_data = {},
                                         .pty = repl,
                                         .pty_cols = 100,
                                         .pty_rows = 30});
    REQUIRE(lol.has_value());
    if (repl) {
        REQUIRE(lol->wait_for_output("❯", 60s, 2));
        REQUIRE(quit(*lol).has_value());
        return;
    }
    const auto exit = lol->wait(90s);
    INFO(lol->out() << lol->err());
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == (init ? 1 : 0));
    if (init) { // the environment's key works; it asked for more, and had no one to answer
        CHECK(lol->err().contains("add another provider?"));
        CHECK(lol->err().contains("init cancelled"));
    }
}

const std::vector<std::vector<std::string>> kStarts{
    {}, {"-p", "run one command"}, {"models"}, {"init"}};

void closes_an_open_home(bool linked) {
    const int umask = GENERATE(0002, 0022);
    const auto args = GENERATE(from_range(kStarts));
    CAPTURE(umask, linked, args);
    const auto r = rig();
    const auto home = r.world.home() / ".lol";
    const auto real = linked ? r.world.home() / "elsewhere" : home;
    fs::create_directory(real);
    REQUIRE(::chmod(real.c_str(), 0775) == 0);
    if (linked) {
        fs::create_directory_symlink(real, home);
    }
    start_lol(r, umask, args);
    CHECK(mode_of(real) == 0700);
    CHECK(fs::is_symlink(home) == linked);
}

} // namespace

TEST_CASE("e2e: the first start of any kind makes ~/.lol for its owner only", "[e2e]") {
    const int umask = GENERATE(0002, 0022);
    const auto args = GENERATE(from_range(kStarts));
    CAPTURE(umask, args);
    const auto r = rig();
    start_lol(r, umask, args);
    const auto home = r.world.home() / ".lol";
    CHECK(mode_of(home) == 0700);
    if (args.empty() || args.front() == "-p") { // the starts that open a session
        CHECK(fs::exists(home / "logs/lol.log"));
        CHECK(fs::exists(home / "locks"));
    }
    for (const auto& entry : fs::directory_iterator(home)) {
        if (entry.is_directory()) {
            CHECK(mode_of(entry.path()) == 0700);
        }
    }
}

TEST_CASE("e2e: a start closes a ~/.lol that is open to others", "[e2e]") {
    closes_an_open_home(/*linked=*/false);
}

TEST_CASE("e2e: a start closes the open directory a ~/.lol symlink names", "[e2e]") {
    closes_an_open_home(/*linked=*/true);
}

TEST_CASE("e2e: a command's saved output is private, and what the command makes is not changed",
          "[e2e]") {
    const int umask = GENERATE(0002, 0022);
    CAPTURE(umask);
    const auto r = rig();
    start_lol(r, umask, {"-p", "run one command"});
    CHECK(mode_of(r.repo.root() / "made") == (0666 & ~umask)); // lol's own umask stays the user's
    int saved = 0;
    for (const auto& root : {r.repo.root() / "tmp", r.world.home() / ".cache/lol"}) {
        std::error_code ec; // only one of the two is there
        for (const auto& entry : fs::recursive_directory_iterator(root, ec)) {
            if (entry.is_regular_file()) {
                CHECK(mode_of(entry.path()) == 0600);
                ++saved;
            }
        }
    }
    CHECK(saved > 0);
}
