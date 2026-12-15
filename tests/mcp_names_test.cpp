#include "lol/tools/mcp/names.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

using lol::tools::mcp::NameTable;
using lol::tools::mcp::server_prefix;
using lol::tools::mcp::wire_name;

namespace {

bool valid(const std::string& n) {
    if (n.size() > 64) {
        return false;
    }
    for (const char c : n) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

std::size_t delimiters(const std::string& n) {
    std::size_t count = 0;
    for (std::size_t i = 0; i + 1 < n.size(); ++i) {
        if (n[i] == '_' && n[i + 1] == '_') {
            ++count;
            ++i;
        }
    }
    return count;
}

} // namespace

TEST_CASE("mcp names: a dirty server or tool name is cleaned and hashed", "[tools][mcp]") {
    const auto n = wire_name("my.server", "do thing!");
    CHECK(valid(n));
    CHECK(n.starts_with("mcp__my_server__do_thing_"));
    CHECK(delimiters(n) == 3);                       // hashed names carry a third delimiter
    CHECK(n == wire_name("my.server", "do thing!")); // stable across runs
}

TEST_CASE("mcp names: an over-long name is shortened to 64 chars with a hash", "[tools][mcp]") {
    const std::string tool(100, 'a');
    const auto n = wire_name(std::string(50, 's'), tool);
    CHECK(n.size() <= 64);
    CHECK(valid(n));
    CHECK(n.starts_with("mcp__" + std::string(32, 's') + "__"));
    CHECK(n != wire_name(std::string(50, 's'), tool + "b")); // the hash tells them apart
}

TEST_CASE("mcp names: empty segments become x, runs of _ collapse", "[tools][mcp]") {
    CHECK(wire_name("", "t").starts_with("mcp__x__t__"));
    CHECK(wire_name("a", "%%%").starts_with("mcp__a__"));
    const auto n = wire_name("a__b", "c");
    CHECK(n.starts_with("mcp__a_b__c__"));
}

TEST_CASE("mcp names: a clean name has exactly two delimiters", "[tools][mcp]") {
    const auto n = wire_name("github", "list_issues");
    CHECK(n == "mcp__github__list_issues");
    CHECK(delimiters(n) == 2);
    CHECK(server_prefix("github") == "mcp__github__");
}

TEST_CASE("mcp names: raw identities never share a name and every name resolves back",
          "[tools][mcp]") {
    NameTable t;
    const auto a = t.assign("s", "x__y");
    const auto b = t.assign("s", "x__y"); // same tool again: same name
    CHECK(a == b);
    // "a.b" cleans to the segment of "a_b"; the hash keeps them apart.
    const auto c1 = t.assign("a_b", "tool");
    const auto c2 = t.assign("a.b", "tool");
    CHECK(c1 != c2);
    REQUIRE(t.lookup(c1));
    REQUIRE(t.lookup(c2));
    CHECK(t.lookup(c1)->server == "a_b");
    CHECK(t.lookup(c2)->server == "a.b");
    CHECK_FALSE(t.lookup("mcp__nope__x"));
}
