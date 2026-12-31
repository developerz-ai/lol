// The bytes of a request. A vendor's prompt cache is keyed by them, and so is Claude's signed
// thinking: one key that moves makes every user's next request a cold read of the whole
// conversation. So what v1.13.0 sent, which still built a tree of it, is kept, and each case has to
// come out the same. Changed since then: calls that had the whole conversation refused, by their
// arguments (no JSON of an object), their id (Claude) or their name.

#include "lol/provider/estimate.hpp"
#include "lol/provider/json_util.hpp"
#include "lol/provider/json_writer.hpp"

#include "provider_encode_cases.hpp"
#include "support/provider_fakes.hpp"

#include <boost/json/serialize.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace lol::provider;
using namespace lol::provider::testing;

namespace {

// With these every branch of the three encoders is taken (gcov, on v1.13.0's).
constexpr std::uint64_t kSeeds = 160;

std::filesystem::path bodies_path() {
    return std::filesystem::path(LOL_SOURCE_DIR) / "tests" / "fixtures" / "encode" / "bodies.txt";
}

// `<case> <dialect> <size of the body> <hash of url, headers and body>`, and of a case written by
// hand the body too, to read what changed.
std::string line_of(const EncodeCase& c, bool whole) {
    const auto request = encode(c.endpoint, c.request);
    return std::format("{} {} {} {}{}{}",
                       c.name,
                       to_string(c.endpoint.dialect),
                       request.body.size(),
                       short_hash(wire(request)),
                       whole ? " " : "",
                       whole ? request.body : "");
}

std::vector<std::string> lines_now() {
    std::vector<std::string> lines;
    for (const auto dialect : kDialects) {
        for (const auto& c : hand_cases(dialect)) {
            lines.push_back(line_of(c, true));
        }
    }
    for (std::uint64_t seed = 0; seed < kSeeds; ++seed) {
        for (const auto dialect : kDialects) {
            lines.push_back(line_of(dice_case(seed, dialect), false));
        }
    }
    return lines;
}

} // namespace

TEST_CASE("encode: every body is, byte for byte, the one that is kept", "[provider][encode]") {
    const auto now = lines_now();
    // Read once, before anything else runs in this test.
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    if (const char* w = std::getenv("LOL_WRITE_BODIES"); w != nullptr && std::string{w} == "1") {
        std::ofstream out(bodies_path(), std::ios::binary);
        for (const auto& line : now) {
            out << line << '\n';
        }
    }
    INFO("a changed line is a cold cache for every user. When that is meant: "
         "LOL_WRITE_BODIES=1 ctest --preset debug -R 'encode: every body', and review the diff");
    std::istringstream kept(read_file(bodies_path()));
    std::string line;
    std::size_t at = 0;
    for (; std::getline(kept, line); ++at) {
        REQUIRE(at < now.size());
        CHECK(now[at] == line);
    }
    CHECK(at == now.size());
}

TEST_CASE("encode: a body fits the room made for it", "[provider][encode]") {
    const auto dialect = GENERATE(from_range(kDialects));
    CAPTURE(to_string(dialect));
    const std::string code = "    if (const auto* text = v.if_string(); text != nullptr) {\n"
                             "        return write(out, \"a string\", *text);\n    }\n";
    std::string file;
    for (int i = 0; i < 20; ++i) {
        file += code;
    }
    Request request{.model = "claude-opus-5-5", .system = file};
    for (int step = 0; step < 200; ++step) {
        const auto id = std::format("call_{}", step);
        request.messages.push_back(
            Message{.role = Role::assistant,
                    .parts = {Thinking{.text = "Now that.", .signature = std::string(400, 's')},
                              ToolCall{.id = id,
                                       .name = "edit",
                                       .args = {{"path", "src/a.cpp"}, {"new_text", code}}}},
                    .provider = "here"});
        request.messages.push_back(
            Message{.role = Role::tool, .parts = {ToolResult{.call_id = id, .content = file}}});
    }
    const auto body = encode({.name = "here", .dialect = dialect}, request).body;
    CHECK(body.size() <= body_bytes(request));
    CHECK(body_bytes(request) < body.size() * 3 / 2);
}

TEST_CASE("json writer: commas come by themselves", "[provider][encode]") {
    json::Writer out;
    out.begin_object().key("a").begin_array().end_array();
    out.key("b").begin_array().number(1).string("[").string("{").string(":").null().end_array();
    out.key("c").begin_object().end_object().member("d", true).member("e", "").end_object();
    const auto out_text = std::move(out).take();
    CHECK(out_text == R"({"a":[],"b":[1,"[","{",":",null],"c":{},"d":true,"e":""})");

    json::Writer list;
    list.begin_array().begin_object().end_object().begin_object().member("", false).end_object();
    list.begin_array().begin_array().end_array().end_array().boolean(true).end_array();
    const auto list_text = std::move(list).take();
    CHECK(list_text == R"([{},{"":false},[[]],true])");
}

TEST_CASE("json writer: members of every kind", "[provider][encode]") {
    const std::string text = "of a string";
    json::Writer out;
    out.begin_object()
        .member("literal", "no bool") // a pointer
        .member("string", text)
        .member("least", std::numeric_limits<std::int64_t>::min())
        .member("most", std::numeric_limits<std::int64_t>::max())
        .member("zero", 0)
        .member("object", boost::json::object{{"x", {1, 2.5, nullptr}}})
        .end_object();
    const auto out_text = std::move(out).take();
    CHECK(out_text == R"({"literal":"no bool","string":"of a string","least":-9223372036854775808,)"
                      R"("most":9223372036854775807,"zero":0,"object":{"x":[1,2.5E0,null]}})");
}

TEST_CASE("json writer: a string in pieces is the string of all of them", "[provider][encode]") {
    json::Writer pieces;
    pieces.begin_array().begin_string().add("a\"").add("").add("\n\\b").add("\x01").end_string();
    pieces.begin_string().end_string().end_array();
    const auto pieces_text = std::move(pieces).take();
    CHECK(pieces_text == R"(["a\"\n\\b\u0001",""])");

    // The JSON of an object as a string, twice: nothing of the first stays for the second.
    json::Writer inside;
    inside.begin_array().string_of({{"path", "a \"b\"\n"}}).string_of({}).end_array();
    const auto inside_text = std::move(inside).take();
    CHECK(inside_text == R"(["{\"path\":\"a \\\"b\\\"\\n\"}","{}"])");
}

TEST_CASE("json writer: what is known only at the end is put in its place", "[provider][encode]") {
    json::Writer out;
    out.begin_array().begin_object().member("a", 1).end_object();
    const auto end = out.size() - 1;
    CHECK(out.at(end) == '}');
    out.string("after").end_array();
    out.insert(end, R"(,"mark":true)");
    const auto out_text = std::move(out).take();
    CHECK(out_text == R"([{"a":1,"mark":true},"after"])");
}

TEST_CASE("json writer: any value is written as Boost writes it", "[provider][encode]") {
    Dice dice{20261228};
    for (int round = 0; round < 500; ++round) {
        const auto object = dice_object(dice, 4);
        const auto boosts = boost::json::serialize(object);
        REQUIRE(json::serialized(object) == boosts);
        REQUIRE(json::size_of(object) == boosts.size());
    }
}
