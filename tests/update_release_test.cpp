#include "lol/update/release.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>

using namespace lol::update;

namespace {

constexpr std::string_view kSum =
    "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";

} // namespace

TEST_CASE("parse_release rejects malformed JSON", "[update]") {
    for (const auto* bad : {"",
                            "{",
                            "[]",
                            R"({"assets":[]})",
                            R"({"tag_name":"latest","assets":[]})",
                            R"({"tag_name":"v1.0.0"})",
                            R"({"tag_name":"v1.0.0","assets":[{"name":"x"}]})",
                            R"({"tag_name":"v1.0.0","assets":[1]})"}) {
        INFO(bad);
        const auto r = parse_release(bad);
        REQUIRE(!r.has_value());
        CHECK(r.error().code == Code::bad_release);
    }
}

TEST_CASE("parse_release reads tag, notes and assets", "[update]") {
    const auto r = parse_release(R"({"tag_name":"v0.2.0","body":"notes","assets":[
        {"name":"SHA256SUMS","browser_download_url":"https://x/SHA256SUMS","size":1}]})");
    REQUIRE(r.has_value());
    CHECK(r->tag == "v0.2.0");
    CHECK(r->version.str() == "0.2.0");
    CHECK(r->notes == "notes");
    REQUIRE(r->asset("SHA256SUMS") != nullptr);
    CHECK(r->asset("SHA256SUMS")->url == "https://x/SHA256SUMS");
    CHECK(r->asset("nope") == nullptr);
}

TEST_CASE("parse_newest_release skips drafts and picks the highest version", "[update]") {
    CHECK(parse_newest_release("[]").error().code == Code::no_asset);
    const auto r = parse_newest_release(R"([
        {"tag_name":"v0.3.0","draft":true,"assets":[]},
        {"tag_name":"v0.2.0","assets":[]},
        {"tag_name":"v0.2.1-rc.1","prerelease":true,"assets":[]},
        {"tag_name":"v0.1.0","assets":[]}])");
    REQUIRE(r.has_value());
    CHECK(r->tag == "v0.2.1-rc.1");
}

TEST_CASE("find_checksum rejects malformed lines", "[update]") {
    CHECK(find_checksum("nothex  lol-linux-x86_64.gz\n", "lol-linux-x86_64.gz").error().code ==
          Code::bad_release);
    CHECK(!find_checksum(std::string{kSum} + "lol", "lol").has_value());
    CHECK(!find_checksum(std::string{kSum.substr(1)} + "   lol", "lol").has_value());
}

TEST_CASE("find_checksum finds text and binary mode entries", "[update]") {
    const auto sums =
        std::format("{}  lol-linux-x86_64.gz\r\n{} *lol-linux-aarch64.gz\n\n", kSum, kSum);
    CHECK(find_checksum(sums, "lol-linux-x86_64.gz").value() == kSum);
    CHECK(find_checksum(sums, "lol-linux-aarch64.gz").value() == kSum);
    CHECK(find_checksum(sums, "lol-linux-x86_64.tar.gz").value() == std::nullopt);
    CHECK(binary_asset_name("linux-aarch64") == "lol-linux-aarch64.gz");
}

TEST_CASE("notes_head keeps the first non-empty lines", "[update]") {
    CHECK(notes_head("", 3).empty());
    CHECK(notes_head("a\n\n  \r\nb\r\nc\nd\n", 3) == "a\nb\nc\n");
}
