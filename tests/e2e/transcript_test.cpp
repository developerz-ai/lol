// A summary replaces the conversation, and what it leaves out is not lost: the model greps an error
// that it saw before two of them, in this lol or in the one that resumes the session.
#include "lol/app/session.hpp"
#include "lol/store/db.hpp"

#include "support/anthropic_sse.hpp"
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/live_session.hpp"
#include "support/lol.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol;
using namespace lol::e2e;
namespace fs = std::filesystem;

namespace {

constexpr auto kModel = "claude-e2e-1";
constexpr std::string_view kError = "E4711: flux valve 8812 stuck";

// What the model does next, given what it was sent.
using Turn = std::function<std::vector<Block>(const HttpRequest&)>;

Call bash(std::string id, std::string_view command) {
    return {std::move(id), "bash", std::format(R"({{"command":{}}})", json_quote(command))};
}

Turn done() {
    return [](const HttpRequest&) {
        return std::vector<Block>{Say{"done\nChanged: nothing.\nVerified: nothing to run.\n"
                                      "Deferred: nothing.\nNext: nothing."}};
    };
}

// Reads four files, 48 KB together. A summary keeps the newest 80 KB word for word.
Turn reads(int first) {
    return [first](const HttpRequest&) {
        std::vector<Block> blocks;
        for (int i = first; i < first + 4; ++i) {
            blocks.emplace_back(bash(std::format("r{}", i), std::format("cat notes-{}.txt", i)));
        }
        return blocks;
    };
}

// Where the model was told last that its scratchpad is: the system prompt is older than the news.
std::string scratchpad_in(const HttpRequest& request) {
    constexpr std::string_view kLine = "- scratchpad: ";
    const auto body = boost::json::parse(request.body).as_object();
    for (const auto* key : {"messages", "system"}) {
        const auto text = boost::json::serialize(body.at(key));
        if (const auto at = text.rfind(kLine); at != std::string::npos) {
            const auto from = at + kLine.size();
            return text.substr(from, text.find(' ', from) - from);
        }
    }
    return "/no-scratchpad";
}

bool is_summary(const HttpRequest& r) {
    return r.body.contains("Summarise this session so an agent");
}

HttpResponse reply(const std::vector<Block>& blocks) {
    return {.status = 200,
            .content_type = "text/event-stream",
            .body = anthropic_sse(blocks, kModel),
            .event_gap = {}};
}

struct Rig {
    // The provider's thread alone uses it while a line runs.
    std::shared_ptr<std::vector<Turn>> turns = std::make_shared<std::vector<Turn>>();
    std::unique_ptr<FakeProvider> provider = start(turns);
    FixtureRepo repo = make_repo();
    LolWorld world{provider->base_url()};
    SealedEnv env{world};

    static std::unique_ptr<FakeProvider> start(const std::shared_ptr<std::vector<Turn>>& turns) {
        auto made = FakeProvider::start(
            [turns, next = std::size_t{0}](const HttpRequest& r) mutable -> HttpResponse {
                if (r.method == "GET") {
                    return {.status = 200,
                            .content_type = "application/json",
                            .body = models_json(std::vector<std::string>{kModel}),
                            .event_gap = {}};
                }
                if (is_summary(r)) {
                    return reply({Say{"THE-SUMMARY"}});
                }
                if (next >= turns->size()) {
                    return {.status = 400,
                            .content_type = "application/json",
                            .body = R"({"type":"error","error":{"type":"invalid_request_error",)"
                                    R"("message":"no turn left in the script"}})",
                            .event_gap = {}};
                }
                return reply((*turns)[next++](r));
            });
        REQUIRE(made.has_value());
        return std::move(*made);
    }

    static FixtureRepo make_repo() {
        auto made = FixtureRepo::create("calc", {.with_origin = false});
        REQUIRE(made.has_value());
        std::ofstream(made->root() / "build.log") << "make all\n" << kError << "\nmake: stopped\n";
        for (int i = 0; i < 16; ++i) {
            std::ofstream out(made->root() / std::format("notes-{}.txt", i));
            for (int line = 0; line < 135; ++line) {
                out << std::format("note {} line {} of words that nobody needs again, one after "
                                   "the other, up to the end of it\n",
                                   i,
                                   line);
            }
        }
        return std::move(*made);
    }

    [[nodiscard]] std::unique_ptr<app::Session> open(bool resume = false) const {
        cli::Run run;
        if (resume) {
            run.resume = "last";
        }
        return open_session(repo.root(), nullptr, run);
    }

    // Main's requests so far, without those for a summary.
    [[nodiscard]] std::vector<HttpRequest> asked() const {
        auto all = provider->requests();
        std::erase_if(all, [](const HttpRequest& r) { return r.method == "GET" || is_summary(r); });
        return all;
    }

    // The request that carries the result of the call with this id first.
    [[nodiscard]] HttpRequest after(std::string_view call) const {
        const auto result = std::format(R"("tool_use_id":"{}")", call);
        for (const auto all = asked(); const auto& r : all) {
            if (r.body.contains(result)) {
                return r;
            }
        }
        FAIL("no request after " << call);
        return {};
    }
};

std::size_t count(std::string_view text, std::string_view needle) {
    std::size_t n = 0;
    for (auto at = text.find(needle); at != std::string_view::npos;
         at = text.find(needle, at + needle.size())) {
        ++n;
    }
    return n;
}

std::string slurp(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

void says(app::Session& session, std::string_view line) {
    const auto out = session.run_line(std::string{line});
    INFO(line << ": " << out.report);
    REQUIRE(out.exit == app::Exit::done);
}

} // namespace

TEST_CASE("e2e: what a summary replaced is found again with grep, two summaries and a resume later",
          "[e2e]") {
    // Warm: a request went out behind the last summary, so the resume repeats its prompt for the
    // vendor's cache, old scratchpad and all, and only tells of the new one.
    const bool warm = GENERATE(false, true);
    INFO("the conversation is still cached: " << warm);
    Rig r;
    *r.turns = {[](const HttpRequest&) { return std::vector<Block>{bash("log", "cat build.log")}; },
                reads(0),
                reads(4),
                done(),
                reads(8),
                reads(12),
                done()};
    if (warm) {
        r.turns->push_back(done());
    }
    r.turns->push_back([](const HttpRequest& asked) {
        return std::vector<Block>{bash(
            "found", std::format("grep -n 'flux valve' {}/history.txt", scratchpad_in(asked)))};
    });
    r.turns->push_back(done());

    std::string first_pad;
    {
        const auto session = r.open();
        says(*session, "why does the build stop?");
        first_pad = scratchpad_in(r.after("log"));
        CHECK(r.after("log").body.contains(kError));
        fs::remove(r.repo.root() / "build.log"); // the conversation alone has it now
        REQUIRE(session->compact_now());
        CHECK(count(slurp(fs::path{first_pad} / "history.txt"), kError) == 1);
        says(*session, "read the other notes");
        REQUIRE(session->compact_now());
        if (warm) {
            says(*session, "are you there?");
        }
    }
    CHECK_FALSE(fs::exists(first_pad));

    const auto before = r.asked().size();
    const auto session = r.open(true);
    says(*session, "which valve was it?");
    const auto requests = r.asked();
    REQUIRE(requests.size() == before + 2);
    const auto& asked = requests[before];
    CHECK(asked.body.contains("THE-SUMMARY"));
    CHECK(asked.body.contains("word for word in history.txt in your scratchpad: grep it"));
    CHECK_FALSE(asked.body.contains("E4711"));
    const auto pad = scratchpad_in(asked);
    CHECK(pad != first_pad);
    CHECK(requests[before + 1].body.contains(kError));

    // Both summaries kept the notes read last: they stand there once all the same.
    const auto text = slurp(fs::path{pad} / "history.txt");
    for (const int note : {0, 5, 9, 15}) {
        CAPTURE(note);
        CHECK(count(text, std::format("note {} line 3 of words", note)) == 1);
    }
}

TEST_CASE("e2e: a summary of messages that lol.db had no room for names no file with them",
          "[e2e]") {
    // Failure first: the file was written from what lol.db had, and the summary called it whole.
    Rig r;
    *r.turns = {done(), done(), done()};
    const auto session = r.open();
    auto db = store::Db::open(r.world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    const auto summed_up = [&](std::string_view line) {
        REQUIRE(session->compact_now());
        says(*session, line);
        const auto body = r.asked().back().body;
        CHECK(body.contains("THE-SUMMARY"));
        return body.contains("word for word in history.txt");
    };
    REQUIRE(db->exec("CREATE TRIGGER full BEFORE INSERT ON messages "
                     "BEGIN SELECT RAISE(ABORT, 'disk full'); END"));
    says(*session, "what is in here?");
    REQUIRE(db->exec("DROP TRIGGER full"));
    CHECK_FALSE(summed_up("and now?"));
    CHECK(summed_up("and then?")); // there is room again, and all that this one replaced was saved
}
