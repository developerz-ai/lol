// `lol -p … > out.txt 2> err.txt` in a repo: the files that were untracked before the run, the ones
// lol itself prints into among them, are nobody's work item, and the report survives a judge that
// asks about them all the same. Seen on v1.1.0.
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::e2e;

namespace {

constexpr std::string_view kTheirs = "Uncommitted before the request started";
constexpr std::string_view kReport = "calc.sh adds again.\n"
                                     "Root cause: it subtracted.\n"
                                     "Changed:   calc.sh\n"
                                     "Verified:  ./test.sh, ok\n"
                                     "Deferred:  none\n"
                                     "Next:      nothing";
constexpr std::string_view kLater = "The three files carry times from before the run.";

Call bash(std::string id, std::string_view command) {
    return Call{std::move(id), "bash", std::format(R"({{"command":{}}})", json_quote(command))};
}

struct Rig {
    ScriptedModel model;
    std::unique_ptr<FakeProvider> provider;
    FixtureRepo repo;
    LolWorld world;

    void put(std::string_view rel, std::string_view text) const {
        const auto path = repo.root() / rel;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary) << text;
    }

    // `lol <args> > out.txt 2> err.txt`, as a shell in the repo runs it.
    [[nodiscard]] Captured run_into_files(std::string_view args) const {
        auto ran = run_capture(
            {"/bin/sh",
             "-c",
             std::format("exec '{}' {} > out.txt 2> err.txt", lol_binary().string(), args)},
            repo.root(),
            world.env());
        if (!ran) {
            FAIL(ran.error());
        }
        return std::move(*ran);
    }

    [[nodiscard]] std::vector<std::string> judged() const {
        std::vector<std::string> out;
        for (const auto& r : provider->requests()) {
            if (r.body.contains("You are the judge")) {
                out.push_back(r.body);
            }
        }
        return out;
    }
};

// The run seen on v1.1.0: a fix, a check that also lists the tree, a whole report; the judge asks
// about the files that were there before, and the model's answer to that is its last word.
Rig rig() {
    ScriptedModel model{"claude-e2e-1"};
    model.main({{bash("fix", "sed -i 's/ - / + /' calc.sh && ./test.sh && git status --short")},
                {Say{std::string{kReport}}},
                {bash("look", "stat -c '%n %y' notes/a.pyc out.txt err.txt")},
                {Say{std::string{kLater}}}});
    model.judge({ScriptedModel::not_met("Verify that the pre-existing notes/a.pyc, err.txt and "
                                        "out.txt were not modified during the run"),
                 ScriptedModel::met()});
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create("calc", {.with_origin = false});
    REQUIRE(repo.has_value());
    const auto url = (*provider)->base_url();
    Rig r{.model = std::move(model),
          .provider = std::move(*provider),
          .repo = std::move(*repo),
          .world = LolWorld{url}};
    r.put("notes/a.pyc", "there before\n");
    return r;
}

// The parts of a judge request that hold the run's own changes, and what was there before it.
std::string_view run_part(std::string_view body) {
    const auto from = body.find("Diff vs");
    REQUIRE(from != std::string_view::npos);
    return body.substr(from, body.find(kTheirs, from) - from);
}

std::string_view found_part(std::string_view body) {
    const auto from = body.find(kTheirs);
    REQUIRE(from != std::string_view::npos);
    return body.substr(from, body.find("PR states", from) - from);
}

} // namespace

TEST_CASE("e2e: the files a run found, lol's own output among them, are told as unchanged",
          "[e2e]") {
    const Rig r = rig();
    const auto ran = r.run_into_files("-p 'the check fails, fix it'");
    INFO(show(ran));
    INFO(r.model.misses_text());
    CHECK(ran.exit.code == 0);
    const auto judged = r.judged();
    REQUIRE(judged.size() == 2);
    for (const auto& body : judged) {
        INFO(body);
        const auto run = run_part(body);
        CHECK(run.contains("calc.sh"));
        for (const auto* name : {"notes/a.pyc", "out.txt", "err.txt"}) {
            CHECK_FALSE(run.contains(name)); // lol's stderr grew: no change of the run's
        }
        const auto found = found_part(body);
        CHECK(found.contains("notes/a.pyc (unchanged since)"));
        CHECK(found.contains("err.txt (lol's own output)"));
        CHECK(found.contains("out.txt (lol's own output)"));
        CHECK_FALSE(found.contains("changed further"));
    }
}

TEST_CASE("e2e: a judge round after the report adds to it, and never replaces it", "[e2e]") {
    std::string plain;
    {
        const Rig r = rig();
        const auto ran = r.run_into_files("-p 'the check fails, fix it'");
        INFO(show(ran));
        CHECK(ran.exit.code == 0);
        plain = r.repo.read("out.txt").value_or("<gone>");
    }
    INFO(plain);
    CHECK(plain.contains("Changed:   calc.sh"));
    CHECK(plain.contains("Verified:  ./test.sh, ok"));
    CHECK(plain.contains(kLater));

    const Rig r = rig();
    const auto ran = r.run_into_files("--json -p 'the check fails, fix it'");
    CHECK(ran.exit.code == 0);
    const auto events = r.repo.read("out.txt").value_or("");
    INFO(events);
    const auto done = events.rfind(R"({"t":"done")");
    REQUIRE(done != std::string::npos);
    const auto event =
        boost::json::parse(std::string_view{events}.substr(done, events.find('\n', done) - done));
    CHECK(std::string{event.at("report").as_string()} + "\n" == plain);
}
