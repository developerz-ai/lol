#include "lol/tools/lru.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

using lol::tools::Lru;

namespace {

std::vector<std::string> keys(const Lru<int>& lru) {
    std::vector<std::string> out;
    for (const auto& [k, v] : lru) {
        out.push_back(k);
    }
    return out;
}

} // namespace

TEST_CASE("lru: past the capacity the least recently used key goes", "[tools][lru]") {
    Lru<int> lru(3);
    lru.put("a", 1);
    lru.put("b", 2);
    lru.put("c", 3);
    REQUIRE(lru.touch("a") != nullptr); // a is now the most recent; b the least
    lru.put("d", 4);
    CHECK(lru.size() == 3);
    CHECK_FALSE(lru.contains("b"));
    CHECK(keys(lru) == std::vector<std::string>{"d", "a", "c"});
}

TEST_CASE("lru: find does not reorder, put replaces in place and moves to the front",
          "[tools][lru]") {
    Lru<int> lru(2);
    lru.put("a", 1);
    lru.put("b", 2);
    REQUIRE(lru.find("a") != nullptr);
    CHECK(*lru.find("a") == 1);
    CHECK(keys(lru) == std::vector<std::string>{"b", "a"});
    lru.put("a", 10);
    CHECK(lru.size() == 2);
    CHECK(*lru.find("a") == 10);
    CHECK(keys(lru) == std::vector<std::string>{"a", "b"});
    CHECK(lru.find("zz") == nullptr);
    CHECK(lru.touch("zz") == nullptr);
}

TEST_CASE("lru: erase drops the key and its index entry", "[tools][lru]") {
    Lru<int> lru(2);
    lru.put("a", 1);
    CHECK(lru.erase("a"));
    CHECK_FALSE(lru.erase("a"));
    CHECK(lru.size() == 0);
    lru.put("b", 2);
    lru.put("c", 3);
    lru.put("d", 4); // b goes; the erased a never counted
    CHECK(keys(lru) == std::vector<std::string>{"d", "c"});
}

TEST_CASE("lru: a moved map keeps working (its index points into its own nodes)", "[tools][lru]") {
    Lru<int> a(2);
    a.put("x", 1);
    Lru<int> b = std::move(a);
    REQUIRE(b.find("x") != nullptr);
    b.put("y", 2);
    b.put("z", 3);
    CHECK_FALSE(b.contains("x"));
}
