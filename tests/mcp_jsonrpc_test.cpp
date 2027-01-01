#include "lol/tools/mcp/client.hpp"
#include "lol/tools/mcp/http.hpp"
#include "lol/tools/mcp/jsonrpc.hpp"

#include "support/tools_fakes.hpp"

#include <boost/json/parse.hpp>
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <vector>

using namespace lol::tools::mcp;
using lol::test::must;
namespace json = boost::json;

TEST_CASE("mcp jsonrpc: a line past the cap fails the stream for good", "[tools][mcp]") {
    LineFramer f(16);
    std::vector<std::string> lines;
    const auto collect = [&lines](std::string_view l) { lines.emplace_back(l); };
    REQUIRE(f.feed("0123456789", collect));
    const auto r = f.feed("0123456789", collect); // 20 bytes, no newline
    REQUIRE_FALSE(r);
    CHECK(r.error().find("not framing its stream") != std::string::npos);
    CHECK(lines.empty());
}

TEST_CASE("mcp jsonrpc: lines split at any byte are reassembled", "[tools][mcp]") {
    const std::string stream = "{\"a\":1}\n\n{\"b\":2}\n";
    for (std::size_t cut = 0; cut <= stream.size(); ++cut) {
        LineFramer f;
        std::vector<std::string> lines;
        const auto collect = [&lines](std::string_view l) { lines.emplace_back(l); };
        REQUIRE(f.feed(std::string_view(stream).substr(0, cut), collect));
        REQUIRE(f.feed(std::string_view(stream).substr(cut), collect));
        CHECK(lines == std::vector<std::string>{"{\"a\":1}", "", "{\"b\":2}"});
    }
}

TEST_CASE("mcp jsonrpc: a message without jsonrpc 2.0 or with a non-integer error code is "
          "not a reply",
          "[tools][mcp]") {
    // a server's stdout log line that happens to look like a reply must not complete a call
    CHECK_FALSE(classify(json::parse(R"({"id":3,"result":{"ok":true}})")));
    CHECK_FALSE(classify(json::parse(R"({"jsonrpc":"1.0","id":3,"result":{}})")));
    CHECK_FALSE(classify(json::parse(R"({"jsonrpc":2,"id":3,"result":{}})")));
    // a fractional or missing code is malformed, never a throw that kills the reader
    CHECK_FALSE(
        classify(json::parse(R"({"jsonrpc":"2.0","id":4,"error":{"code":1.5,"message":"x"}})")));
    CHECK_FALSE(classify(json::parse(R"({"jsonrpc":"2.0","id":4,"error":{"message":"x"}})")));
    // both result and error: malformed, never a success that hides the error
    CHECK_FALSE(classify(
        json::parse(R"({"jsonrpc":"2.0","id":5,"result":{},"error":{"code":-1,"message":"x"}})")));
}

TEST_CASE("mcp jsonrpc: classify tells responses, errors, notifications and requests apart",
          "[tools][mcp]") {
    CHECK_FALSE(classify(json::parse("42")));
    CHECK_FALSE(classify(json::parse(R"({"jsonrpc":"2.0"})")));
    const auto resp =
        must(classify(json::parse(R"({"jsonrpc":"2.0","id":3,"result":{"ok":true}})")));
    CHECK(resp.kind == Incoming::Kind::response);
    CHECK(id_of(resp.id) == 3);
    const auto err = must(classify(
        json::parse(R"({"jsonrpc":"2.0","id":4,"error":{"code":-32601,"message":"no"}})")));
    CHECK(must(err.error).code == -32601);
    const auto note = must(
        classify(json::parse(R"({"jsonrpc":"2.0","method":"notifications/tools/list_changed"})")));
    CHECK(note.kind == Incoming::Kind::notification);
    const auto req = must(classify(json::parse(R"({"jsonrpc":"2.0","id":"x","method":"ping"})")));
    CHECK(req.kind == Incoming::Kind::request);
    CHECK_FALSE(id_of(req.id)); // lol only issues integer ids
}

TEST_CASE("mcp jsonrpc: an id is the number it was sent as, whatever type it comes back in",
          "[tools][mcp]") {
    // A server in a language of strings or of doubles: its answers were nobody's.
    for (const auto* same : {"7", "\"7\"", "7.0", "7e0"}) {
        CAPTURE(same);
        CHECK(id_of(json::parse(same)) == 7);
        CHECK(id_of_deep(std::format(R"({{"jsonrpc":"2.0","id": {},"result":[)", same)) == 7);
    }
    for (const auto* other :
         {"null", "\"\"", "\"7x\"", "\" 7\"", "\"7\\\"\"", "7.5", "1e300", "[7]", "true"}) {
        CAPTURE(other);
        CHECK_FALSE(id_of(json::parse(other)));
        // One too deep to parse is no other call's either: `"7x"` ended call 7.
        for (const auto* then : {",\"result\":[", "}", "\r\n}"}) {
            CHECK_FALSE(id_of_deep(std::format(R"({{"jsonrpc":"2.0","id":{}{})", other, then)));
        }
    }
    CHECK(id_of_deep("{\"result\":[{\"id\":1}],\"id\"\n:\t7\n}") == 7);
    CHECK(id_of_deep(R"({"jsonrpc":"2.0","method":"id","id":7})") == 7); // a value is no key
    CHECK_FALSE(id_of_deep(R"({"jsonrpc":"2.0","id":)"));                // cut short
    CHECK_FALSE(id_of_deep(R"({"jsonrpc":"2.0","id":"7)"));
}

TEST_CASE("mcp jsonrpc: SSE bodies yield their data payloads", "[tools][mcp]") {
    const auto d =
        sse_data("event: message\r\ndata: {\"a\":\r\ndata: 1}\r\n\r\n: comment\n\ndata: two\n");
    CHECK(d == std::vector<std::string>{"{\"a\":\n1}", "two"});
}

TEST_CASE("mcp client: one bad tool is dropped, the rest kept", "[tools][mcp]") {
    std::vector<std::string> dropped;
    const auto tools = parse_tools(json::parse(R"([
        {"name": "ok", "description": "d", "inputSchema": {"properties": {}}, "annotations": {"readOnlyHint": true}},
        {"name": "bad", "inputSchema": "nope"},
        {"description": "no name"},
        {"name": "noschema"}
    ])")
                                       .as_array(),
                                   dropped);
    REQUIRE(tools.size() == 2);
    CHECK(tools[0].read_only);
    CHECK(tools[0].input_schema.at("type") == "object");
    CHECK(tools[1].name == "noschema");
    CHECK(dropped.size() == 2);
    const auto round = deserialize_tools(serialize_tools(tools));
    REQUIRE(round);
    CHECK(serialize_tools(*round) ==
          serialize_tools(tools)); // cache and live serialise identically
}

TEST_CASE("mcp client: results keep one image and flag errors", "[tools][mcp]") {
    const auto r = convert_result(json::parse(R"({
        "isError": true,
        "content": [
            {"type": "text", "text": "a"},
            {"type": "image", "data": "aGk=", "mimeType": "image/jpeg"},
            {"type": "image", "data": "aGk=", "mimeType": "image/jpeg"},
            {"type": "resource", "resource": {"uri": "file:///x", "text": "body"}},
            {"type": "resource_link", "uri": "file:///y"}
        ]})"));
    CHECK(r.is_error);
    const auto image = must(r.image);
    CHECK(image.media_type == "image/jpeg");
    CHECK(image.base64 == "aGk=");
    CHECK(r.content == "a\n[image omitted: one image per result]\nbody\n[resource file:///y]");
    const auto structured =
        convert_result(json::parse(R"({"content": [], "structuredContent": {"n": 1}})"));
    CHECK(structured.content == R"({"n":1})");
}
