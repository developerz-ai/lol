// The shared conversation (provider/messages.hpp): a copy shares, a change copies one message.

#include "lol/provider/messages.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <iterator>
#include <ranges>
#include <string>
#include <type_traits>
#include <vector>

using namespace lol::provider;

namespace {

Message said(std::string text) {
    return Message{.parts = {Text{std::move(text)}}};
}

} // namespace

TEST_CASE("a copied conversation shares every message", "[provider][messages]") {
    const Messages history{said("one"), said("two"), said("three")};
    const Messages sent = history; // NOLINT(performance-unnecessary-copy-initialization)

    REQUIRE(sent.size() == 3);
    for (std::size_t i = 0; i < history.size(); ++i) {
        CHECK(&sent[i] == &history[i]);
    }
    CHECK(sent == history);
}

TEST_CASE("an edit copies one message and leaves other holders alone", "[provider][messages]") {
    Messages history{said("one"), said("two"), said("three")};
    const Messages sent = history;

    history.edit(1).parts = {Text{"[elided]"}};
    history.push_back(said("four"));

    CHECK(text_of(sent[1]) == "two");
    CHECK(sent.size() == 3);
    CHECK(text_of(history[1]) == "[elided]");
    CHECK(history.size() == 4);
    CHECK(&history[0] == &sent[0]); // the ones not touched are still one copy
    CHECK(&history[2] == &sent[2]);
    CHECK_FALSE(history == sent);

    // Also when nobody else holds it now: a reference to a message never sees it change.
    const Message& before = history[3];
    const auto held = history;
    history.edit(3).parts.emplace_back(Text{"!"});
    CHECK(text_of(before) == "four");
    CHECK(text_of(history[3]) == "four!");
}

TEST_CASE("a conversation reads like a vector of messages", "[provider][messages]") {
    static_assert(std::random_access_iterator<Messages::const_iterator>);
    static_assert(std::ranges::random_access_range<const Messages>);
    static_assert(std::is_same_v<std::ranges::range_reference_t<const Messages>, const Message&>);

    const std::vector<Message> plain{said("a"), said("b"), said("c")};
    Messages m = plain;
    CHECK(std::ranges::equal(m, plain));
    CHECK(std::vector<Message>(m.begin(), m.end()) == plain);
    CHECK(text_of(m.front()) == "a");
    CHECK(text_of(m.back()) == "c");
    CHECK(text_of(*(m | std::views::reverse).begin()) == "c");
    CHECK(m.end() - m.begin() == 3);
    CHECK(m == Messages(plain.begin(), plain.end())); // by value: no message is shared

    m.insert(m.begin() + 1, said("x"));
    m.erase(m.begin() + 2, m.end() - 1);
    m.pop_back();
    REQUIRE(m.size() == 2);
    CHECK(text_of(m[0]) == "a");
    CHECK(text_of(m[1]) == "x");

    Messages tail;
    tail.append(m.begin() + 1, m.end());
    REQUIRE(tail.size() == 1);
    CHECK(&tail[0] == &m[1]);
    tail.clear();
    CHECK(tail.empty());
}
