// What one lol proved of a repository, the next one there is told (decision 024): read from the
// bodies the real binary sends and from its lol.db.
#include "support/anthropic_sse.hpp"
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/repl.hpp"
#include "support/scripted_model.hpp"

#include <SQLiteCpp/Database.h>
#include <SQLiteCpp/Statement.h>
#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::e2e;
namespace fs = std::filesystem;
namespace json = boost::json;

namespace {

constexpr std::string_view kKnown = "- known here (";

Block bash(std::string id, std::string_view command) {
    return Call{std::move(id), "bash", std::format(R"({{"command":{}}})", json_quote(command))};
}

struct World {
    ScriptedModel model{"claude-e2e-1"};
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld lol;

    explicit World(std::vector<ScriptedModel::Turn> turns)
        : provider(FakeProvider::start(script(std::move(turns))).value())
        , repo(FixtureRepo::create("calc", {.with_origin = false}).value())
        , lol(provider->base_url()) {}

    // The systems of main's requests of one run, each whole; no other agent is told.
    std::vector<std::string> run(std::vector<std::string> args) {
        const auto before = provider->requests().size();
        const auto ran = lol.run(repo.root(), std::move(args));
        REQUIRE(ran.has_value());
        INFO(show(*ran) << model.misses_text());
        REQUIRE(ran->exit.code == 0);
        std::vector<std::string> out;
        const auto all = provider->requests();
        for (auto i = before; i < all.size(); ++i) {
            if (all[i].method != "POST") {
                continue;
            }
            const auto body = json::parse(all[i].body).as_object();
            const auto system =
                body.contains("system") ? json::serialize(body.at("system")) : std::string{};
            if (system.contains("# Environment")) {
                out.push_back(system);
                last_body = all[i].body;
            } else {
                CHECK_FALSE(all[i].body.contains(kKnown)); // the judge above all
            }
        }
        REQUIRE_FALSE(out.empty());
        return out;
    }

    [[nodiscard]] std::vector<std::string> rows() const {
        const SQLite::Database db((lol.home() / ".lol" / "lol.db").string());
        SQLite::Statement query(db, "SELECT value FROM kv WHERE key LIKE 'repo:%'");
        std::vector<std::string> out;
        while (query.executeStep()) {
            out.push_back(query.getColumn(0).getString());
        }
        return out;
    }

    std::string last_body;

private:
    Responder script(std::vector<ScriptedModel::Turn> turns) {
        model.main(std::move(turns)).judge({ScriptedModel::met()});
        return model.responder();
    }
};

// The line of the environment block, as it stands in a request's JSON.
std::string known_in(std::string_view system) {
    const auto at = system.find(kKnown);
    return at == system.npos ? std::string{}
                             : std::string{system.substr(at, system.find("\\n", at) - at)};
}

const std::vector<ScriptedModel::Turn> kWork{{bash("a1", "sed -i 's/- \\$2/+ $2/' calc.sh")},
                                             {bash("a2", "./test.sh")},
                                             {bash("a3", "fancylint calc.sh")},
                                             {Say{report("CHECKED")}}};

} // namespace

TEST_CASE("e2e: the next run knows the check and what is missing, until it is there",
          "[e2e][memory]") {
    auto turns = kWork;
    turns.insert(
        turns.begin() + 3,
        ScriptedModel::Turn{bash("a4", "KEY=e2e-not-a-real-key ./test.sh && cd /etc && ls")});
    World w{turns};
    const auto first = w.run({"-p", "make calc add"});
    REQUIRE(first.size() == 5);
    for (const auto& system : first) { // nothing is known, and what is learned waits
        CHECK(system == first.front());
        CHECK(known_in(system).empty());
    }
    const auto rows = w.rows();
    REQUIRE(rows.size() == 1);
    CAPTURE(rows.front());
    CHECK_FALSE(rows.front().contains("e2e-not-a-real-key"));
    CHECK_FALSE(rows.front().contains("KEY"));
    CHECK_FALSE(rows.front().contains("/etc"));

    const auto second = w.run({"-p", "and again"});
    const auto known = known_in(second.front());
    CAPTURE(known);
    CHECK(known.contains("`./test.sh` green, "));
    CHECK(known.ends_with(" · not on PATH: fancylint"));
    CHECK(second.back() == second.front());

    const auto bin = w.lol.home() / "bin";
    fs::create_directories(bin);
    std::ofstream(bin / "fancylint") << "#!/bin/sh\n";
    fs::permissions(bin / "fancylint", fs::perms::owner_all);
    w.lol.path_first(bin);
    const auto third = known_in(w.run({"-p", "and once more"}).front());
    CAPTURE(third);
    CHECK(third.contains("`./test.sh` green, "));
    CHECK_FALSE(third.contains("fancylint"));
}

TEST_CASE("e2e: what a worktree's run proved, the checkout and the next worktree know",
          "[e2e][memory]") {
    World w{kWork};
    CHECK(known_in(w.run({"-w", "a", "-p", "make calc add"}).front()).empty());
    CHECK(known_in(w.run({"-w", "b", "-p", "and there"}).front()).contains("`./test.sh` green, "));
    CHECK(known_in(w.run({"-p", "and here"}).front()).contains("`./test.sh` green, "));
    CHECK(w.rows().size() == 1);
}

TEST_CASE("e2e: a resume keeps its cached prompt and is told what is known since",
          "[e2e][memory][cache]") {
    auto turns = kWork;
    turns.push_back({Say{report("AGAIN")}});
    World w{turns};
    const auto first = w.run({"-p", "make calc add"});
    const auto resumed = w.run({"-c", "-p", "go on"});
    CHECK(resumed.front() == first.back());
    const auto body = json::parse(w.last_body).as_object();
    const auto told = json::serialize(body.at("messages").as_array().back());
    CAPTURE(told);
    CHECK(told.contains(kKnown));
    CHECK(told.contains("`./test.sh` green, "));
}
