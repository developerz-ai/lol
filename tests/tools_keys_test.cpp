#include "lol/config/scrub.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/keys.hpp"

#include "support/fake_key.hpp"
#include "support/tools_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

using lol::tools::Keys;
using lol::tools::MappedFile;

namespace {

using Found = std::vector<std::tuple<std::uint64_t, std::uint64_t, bool>>;

std::optional<lol::tools::KeySpan> next(Keys& keys, std::uint64_t from, std::uint64_t to) {
    const auto found = keys.next(from, to);
    REQUIRE(found);
    return *found;
}

Found all_of(Keys keys) {
    Found out;
    for (std::uint64_t from = 0;;) {
        const auto key = next(keys, from, Keys::kEnd);
        if (!key) {
            return out;
        }
        out.emplace_back(key->begin, key->end, key->broken);
        from = key->end;
    }
}

} // namespace

TEST_CASE("keys: the same ones are found whatever window they lie on the edge of",
          "[tools][keys]") {
    const std::string lines = "alpha-1111\nbravo-2222";
    const lol::config::Scrubber known{std::vector<std::string>{"the-users-own", lines}};
    const auto pem = std::format("{}\r\n{}-----END PRIVATE KEY-----",
                                 lol::test::kPemBegin,
                                 lol::test::pem_body(300, 12, "  ", "\r\n"));
    std::string text;
    Found want;
    const auto put_one = [&](std::string_view key, bool broken) {
        want.emplace_back(text.size(), text.size() + key.size(), broken);
        text.append(key).append("\nb = 2\n");
    };
    for (int i = 0; i < 12; ++i) {
        text += std::string(static_cast<std::size_t>(i * 331), '.');
        put_one("the-users-own", false);
        put_one("alpha-1111\r\nbravo-2222", true);
        put_one(pem, true);
        put_one(lol::test::kPemBegin, false); // only named
    }
    lol::test::TempDir dir;
    const auto path = put(dir, "a.txt", text);
    const auto file = MappedFile::open(path);
    REQUIRE(file);
    for (const std::size_t ahead : {400UZ, 1000UZ, 4096UZ, 5001UZ, 1UZ << 20U}) {
        CAPTURE(ahead);
        CHECK(all_of(Keys(text, &known, ahead)) == want);
        CHECK(all_of(Keys(*file, &known, ahead)) == want);
    }
    // Asked for a place: the key with a byte there, and none that ends in front of it or begins
    // behind it.
    Keys keys(*file, &known, 1);
    for (const auto& [begin, end, broken] : want) {
        CAPTURE(begin, end);
        for (const auto at : {begin, (begin + end) / 2, end - 1}) {
            const auto key = next(keys, at, at + 1).value_or(lol::tools::KeySpan{});
            CHECK(key.begin == begin);
            CHECK(key.end == end);
            CHECK(key.broken == broken);
        }
        CHECK_FALSE(next(keys, end, end + 1));
        CHECK_FALSE(next(keys, begin, begin));
    }
}
