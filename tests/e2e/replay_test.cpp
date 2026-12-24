// Replays (findings/tests.md DZ-5): every tests/e2e/fixtures/replays/*.json is one recorded run —
// the model's replies in order, the files it starts from, the end it must reach — played against
// the real binary behind the strict fake. A bug becomes a file; what a run sends to the model
// gets a ceiling (1.2× the bytes it sent when it was recorded), so context cost is a regression
// test too.
//
// A replay:
// {
//   "why":     "finding id: what broke",
//   "fixture": "calc",                      // tests/e2e/fixtures/<name>, committed on main
//   "model":   "claude-e2e-1",              // optional
//   "context": 40000,                       // optional: the window GET /models lists
//   "reasons": true,                        // optional: GET /models says the model reasons
//   "files":   {"path": <bytes>},           // written and committed on top of the fixture
//   "branch":  <bytes>,                     // optional: checked out before the run
//   "ask":     <bytes>,                     // lol -p <ask>; or "stdin": <bytes> with "args"
//   "args":    ["-p", "x"],                 // optional, replaces -p <ask>
//   "stdin":   <bytes>,                     // optional
//   "main":    [[<block>...], ...],         // turn by turn: {"say"}, {"think"},
//   {"call","id","input"} "judge":   ["met" | <verdict JSON>],    // optional, default ["met"]
//   "expect": {
//     "exit": 0,
//     "files":  {"path": {"equals"|"contains"|"lacks": <bytes>} | {"absent": true}},
//     "calls":  {"<id>": {"ok": true, "contains": "text"}},
//     "stdout": ["text"],
//     "stored": ["text"],                   // in a message lol.db holds
//     "request": {...},                     // fields the first model call carries (a subset)
//     "bytes_sent": 12345                   // bodies of every model call, when recorded
//   }
// }
// <bytes> is a JSON string (UTF-8), {"latin1": "café"} (one byte per code point < 256) or
// {"hex": "636166e9"}: the ways to put bytes that are not UTF-8 in a JSON file.
// Every replay also serves each turn of "main", and leaves only UTF-8 in lol.db. A path in
// "files" stays inside the repo.

#include "lol/store/db.hpp"

#include "../support/strict_wire.hpp"
#include "support/fake_provider.hpp"
#include "support/fixture_repo.hpp"
#include "support/lol.hpp"
#include "support/requests.hpp"
#include "support/scripted_model.hpp"

#include <SQLiteCpp/Column.h>
#include <SQLiteCpp/Statement.h>
#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef LOL_E2E_REPLAYS
#error "LOL_E2E_REPLAYS must list the files in fixtures/replays (set by CMake)"
#endif

using namespace lol::e2e;
namespace json = boost::json;

namespace {

std::string bytes(const json::value& v) {
    if (v.is_string()) {
        return std::string{v.get_string()};
    }
    const auto& o = v.as_object();
    if (const auto* latin1 = o.if_contains("latin1")) {
        std::string out;
        const std::string_view utf8 = latin1->as_string();
        for (std::size_t i = 0; i < utf8.size(); ++i) {
            const auto c = static_cast<unsigned char>(utf8[i]);
            if (c < 0x80) {
                out += static_cast<char>(c);
            } else if ((c & 0xE0U) == 0xC0U && i + 1 < utf8.size()) { // U+0080..U+07FF
                const unsigned cp =
                    ((c & 0x1FU) << 6U) | (static_cast<unsigned char>(utf8[++i]) & 0x3FU);
                if (cp > 0xFF) {
                    throw std::invalid_argument("latin1: a code point above U+00FF");
                }
                out += static_cast<char>(cp);
            } else {
                throw std::invalid_argument("latin1: a code point above U+00FF");
            }
        }
        return out;
    }
    if (const auto* hex = o.if_contains("hex")) {
        const std::string_view h = hex->as_string();
        std::string out;
        for (std::size_t i = 0; i + 1 < h.size(); i += 2) {
            out += static_cast<char>(std::stoi(std::string{h.substr(i, 2)}, nullptr, 16));
        }
        return out;
    }
    throw std::invalid_argument("bytes: a string, {\"latin1\"} or {\"hex\"}");
}

std::vector<Block> turn(const json::value& blocks) {
    std::vector<Block> out;
    for (const auto& b : blocks.as_array()) {
        const auto& o = b.as_object();
        if (const auto* say = o.if_contains("say")) {
            out.emplace_back(Say{bytes(*say)});
        } else if (const auto* think = o.if_contains("think")) {
            out.emplace_back(Think{std::string{think->as_string()}});
        } else {
            out.emplace_back(Call{std::string{o.at("id").as_string()},
                                  std::string{o.at("call").as_string()},
                                  json::serialize(o.at("input"))});
        }
    }
    return out;
}

ScriptedModel script(const json::object& replay) {
    const auto* model = replay.if_contains("model");
    ScriptedModel scripted{model ? std::string{model->as_string()} : "claude-e2e-1"};
    std::vector<ScriptedModel::Turn> turns;
    for (const auto& t : replay.at("main").as_array()) {
        turns.push_back(turn(t));
    }
    scripted.main(std::move(turns));
    if (const auto* context = replay.if_contains("context")) {
        scripted.context(context->as_int64());
    }
    if (const auto* reasons = replay.if_contains("reasons"); reasons && reasons->as_bool()) {
        scripted.reasons();
    }
    std::vector<std::string> verdicts;
    if (const auto* judge = replay.if_contains("judge")) {
        for (const auto& v : judge->as_array()) {
            verdicts.push_back(v.is_string() && v.as_string() == "met" ? ScriptedModel::met()
                                                                       : json::serialize(v));
        }
    } else {
        verdicts.push_back(ScriptedModel::met());
    }
    scripted.judge(std::move(verdicts));
    return scripted;
}

// `rel` under `root`, symlinks followed, or a failed test: a replay touches only its own repo.
std::filesystem::path inside(const std::filesystem::path& root, std::string_view rel) {
    INFO("path " << rel);
    const std::filesystem::path p{rel};
    REQUIRE((!p.empty() && p.is_relative()));
    const auto base = std::filesystem::weakly_canonical(root);
    const auto full = std::filesystem::weakly_canonical(base / p);
    const auto [b, f] = std::ranges::mismatch(base, full);
    REQUIRE((b == base.end() && f != full.end()));
    return full;
}

// Does `got` hold every field of `want`, objects compared field by field?
bool holds(const json::value& got, const json::value& want) {
    if (!want.is_object()) {
        return got == want;
    }
    if (!got.is_object()) {
        return false;
    }
    return std::ranges::all_of(want.get_object(), [&](const auto& field) {
        const auto* g = got.get_object().if_contains(field.key());
        return g != nullptr && holds(*g, field.value());
    });
}

// Every message and session title lol.db holds, read raw: messages::list() would repair bytes
// that are not UTF-8 on the way out.
std::vector<std::string> stored(const LolWorld& world) {
    auto db = lol::store::Db::open(world.home() / ".lol" / "lol.db");
    REQUIRE(db.has_value());
    std::vector<std::string> out;
    for (const auto* sql : {"SELECT content_json FROM messages", "SELECT title FROM sessions"}) {
        SQLite::Statement q(db->raw(), sql);
        while (q.executeStep()) {
            out.push_back(q.getColumn(0).getString());
        }
    }
    return out;
}

void write_file(const std::filesystem::path& path, const std::string& content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << content;
    REQUIRE(out.good());
}

void check_file(const FixtureRepo& repo, const std::string& rel, const json::object& want) {
    INFO("file " << rel);
    const auto path = inside(repo.root(), rel);
    if (want.contains("absent")) {
        CHECK_FALSE(std::filesystem::exists(path));
        return;
    }
    const auto got = repo.read(rel);
    REQUIRE(got.has_value());
    if (const auto* equals = want.if_contains("equals")) {
        CHECK(*got == bytes(*equals));
    }
    if (const auto* contains = want.if_contains("contains")) {
        CHECK(got->contains(bytes(*contains)));
    }
    if (const auto* lacks = want.if_contains("lacks")) {
        CHECK_FALSE(got->contains(bytes(*lacks)));
    }
}

// Plays fixtures/replays/<name> to its recorded end.
void play(const std::string& name) {
    std::ifstream in(fixtures_dir() / "replays" / name, std::ios::binary);
    const std::string text(std::istreambuf_iterator<char>(in), {});
    const auto replay = json::parse(text).as_object();
    INFO(name << ": " << replay.at("why").as_string());
#if !defined(__linux__)
    if (name.contains("branch-latin1") || name.contains("glob-bad-name")) {
        SKIP("macOS takes no name that is not UTF-8, of a file or of a branch");
    }
#endif

    auto model = script(replay);
    auto provider = FakeProvider::start(model.responder());
    REQUIRE(provider.has_value());
    auto repo = FixtureRepo::create(replay.at("fixture").as_string(), {.with_origin = false});
    REQUIRE(repo.has_value());
    if (const auto* files = replay.if_contains("files")) {
        for (const auto& [rel, content] : files->as_object()) {
            write_file(inside(repo->root(), rel), bytes(content));
        }
        REQUIRE(repo->git({"add", "-A"}).has_value());
        REQUIRE(repo->git({"commit", "-q", "-m", "replay files"}).has_value());
    }
    if (const auto* branch = replay.if_contains("branch")) {
        REQUIRE(repo->git({"checkout", "-q", "-b", bytes(*branch)}).has_value());
    }
    LolWorld world{(*provider)->base_url()};
    std::vector<std::string> args;
    if (const auto* given = replay.if_contains("args")) {
        for (const auto& a : given->as_array()) {
            args.push_back(bytes(a));
        }
    } else {
        args = {"-p", bytes(replay.at("ask"))};
    }
    const auto* stdin_data = replay.if_contains("stdin");
    const auto result =
        world.run(repo->root(), args, stdin_data ? bytes(*stdin_data) : std::string{});
    REQUIRE(result.has_value());
    INFO(show(*result));
    INFO("strict refusals:\n" << (*provider)->refusals_text());
    INFO("script misses:\n" << model.misses_text());

    const auto& expect = replay.at("expect").as_object();
    CHECK((*provider)->refusals().empty());
    CHECK(model.misses().empty());
    CHECK(model.main_served() == replay.at("main").as_array().size());
    CHECK(result->exit.code == expect.at("exit").as_int64());
    if (const auto* files = expect.if_contains("files")) {
        for (const auto& [rel, want] : files->as_object()) {
            check_file(*repo, std::string{rel}, want.as_object());
        }
    }
    const auto requests = (*provider)->requests();
    if (const auto* calls = expect.if_contains("calls")) {
        for (const auto& [id, want] : calls->as_object()) {
            INFO("call " << std::string_view{id});
            const auto sent = sent_tool_result(requests, id);
            REQUIRE(sent.has_value());
            const auto got = sent.value_or(SentToolResult{});
            INFO(got.text);
            CHECK(got.is_error == !want.as_object().at("ok").as_bool());
            if (const auto* contains = want.as_object().if_contains("contains")) {
                CHECK(got.text.contains(bytes(*contains)));
            }
        }
    }
    if (const auto* stdout_has = expect.if_contains("stdout")) {
        for (const auto& s : stdout_has->as_array()) {
            CHECK(result->out.contains(bytes(s)));
        }
    }
    if (const auto* want = expect.if_contains("request")) {
        const auto first = std::ranges::find_if(requests, [](const HttpRequest& r) {
            return lol::test::strict::wire_of(r.method, r.target).has_value();
        });
        REQUIRE(first != requests.end());
        INFO("first model call: " << first->body);
        CHECK(holds(json::parse(first->body), *want));
    }
    const auto rows = stored(world);
    for (const auto& row : rows) {
        INFO("stored: " << row);
        CHECK(lol::test::strict::detail::bad_utf8_at(row) == std::string_view::npos);
    }
    if (const auto* stored_has = expect.if_contains("stored")) {
        for (const auto& s : stored_has->as_array()) {
            const auto want = bytes(s);
            INFO("stored text: " << want);
            CHECK(std::ranges::any_of(rows, [&](const auto& row) { return row.contains(want); }));
        }
    }
    std::size_t sent_bytes = 0;
    for (const auto& r : requests) {
        sent_bytes += r.method == "POST" ? r.body.size() : 0;
    }
    INFO("bytes sent to the model: " << sent_bytes);
    if (const auto* recorded = expect.if_contains("bytes_sent")) {
        const auto ceiling = static_cast<std::size_t>(recorded->as_int64()) * 6 / 5;
        CHECK(sent_bytes <= ceiling);
    } else {
        FAIL_CHECK(std::format("no bytes_sent: record {} as the replay's", sent_bytes));
    }
}

class Replay final : public Catch::ITestInvoker {
public:
    explicit Replay(std::string name) : name_(std::move(name)) {}

    void invoke() const override { play(name_); }

private:
    std::string name_;
};

// A test case per file, as TEST_CASE makes one per block: ctest runs them side by side, and names
// the one that is red. The names come from the build, which globs the directory.
int register_replays() {
    int count = 0;
    for (const auto part : std::views::split(std::string_view{LOL_E2E_REPLAYS}, ',')) {
        const std::string name{std::string_view{part}};
        const auto title =
            std::format("e2e: replay {}", std::filesystem::path{name}.stem().string());
        const Catch::AutoReg registered{Catch::Detail::make_unique<Replay>(name),
                                        CATCH_INTERNAL_LINEINFO,
                                        Catch::StringRef{},
                                        Catch::NameAndTags{title, "[e2e][replay]"}};
        ++count;
    }
    return count;
}

const int kReplays = register_replays(); // NOLINT(cert-err58-cpp): out of memory at start ends it

} // namespace

TEST_CASE("e2e: the recorded replays are test cases of their own", "[e2e][replay]") {
    CHECK(kReplays >= 10);
}
