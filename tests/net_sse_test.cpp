#include "lol/net/sse.hpp"
#include "lol/simd/simd.hpp"

#include "support/simd_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory_resource>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using lol::net::Code;
using lol::net::SseEvent;
using lol::net::SseParser;
using namespace std::string_view_literals;

struct Ev {
    Ev(std::string_view e, std::string_view d, std::string_view i = {})
        : event(e), data(d), id(i) {}

    std::string event;
    std::string data;
    std::string id;

    friend bool operator==(const Ev&, const Ev&) = default;
};

Ev copy(const SseEvent& e) {
    return {e.event, e.data, e.id};
}

// Parses `input` fed in the given pieces, then finish().
std::vector<Ev> parse_pieces(const std::vector<std::string_view>& pieces) {
    SseParser parser;
    std::vector<Ev> out;
    for (const auto piece : pieces) {
        parser.feed(piece);
        for (;;) {
            auto ev = parser.next();
            REQUIRE(ev.has_value());
            const auto& event = *ev;
            if (!event) {
                break;
            }
            out.push_back(copy(*event));
        }
    }
    for (;;) {
        auto ev = parser.finish();
        REQUIRE(ev.has_value());
        const auto& event = *ev;
        if (!event) {
            break;
        }
        out.push_back(copy(*event));
    }
    return out;
}

// Every way of cutting the input that matters: whole, at each offset, byte by byte.
void check_all_splits(std::string_view input, const std::vector<Ev>& want) {
    CHECK(parse_pieces({input}) == want);
    for (std::size_t cut = 1; cut < input.size(); ++cut) {
        INFO("split at " << cut);
        CHECK(parse_pieces({input.substr(0, cut), input.substr(cut)}) == want);
    }
    std::vector<std::string_view> bytes;
    bytes.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        bytes.push_back(input.substr(i, 1));
    }
    CHECK(parse_pieces(bytes) == want);
}

// The outcome of parsing `pieces` under a `max_event` limit: the first error, or nullopt.
std::optional<Code> verdict(const std::vector<std::string_view>& pieces, std::size_t max_event) {
    SseParser parser(std::pmr::get_default_resource(), max_event);
    for (const auto piece : pieces) {
        parser.feed(piece);
        for (;;) {
            auto ev = parser.next();
            if (!ev) {
                return ev.error().code;
            }
            if (!*ev) {
                break;
            }
        }
    }
    for (;;) {
        auto ev = parser.finish();
        if (!ev) {
            return ev.error().code;
        }
        if (!*ev) {
            return std::nullopt;
        }
    }
}

void check_verdict_all_splits(std::string_view input,
                              std::size_t max_event,
                              std::optional<Code> want) {
    CHECK(verdict({input}, max_event) == want);
    for (std::size_t cut = 1; cut < input.size(); ++cut) {
        INFO("split at " << cut);
        CHECK(verdict({input.substr(0, cut), input.substr(cut)}, max_event) == want);
    }
    std::vector<std::string_view> bytes;
    bytes.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        bytes.push_back(input.substr(i, 1));
    }
    CHECK(verdict(bytes, max_event) == want);
}

std::string read_fixture(std::string_view name) {
    const auto path = std::filesystem::path(LOL_SOURCE_DIR) / "tests" / "net_fixtures" / name;
    const std::ifstream in(path, std::ios::binary);
    REQUIRE(in.good());
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// Counts every allocation that reaches it.
class CountingResource : public std::pmr::memory_resource {
public:
    std::size_t allocations = 0;
    std::size_t bytes = 0; // of them all
    std::size_t largest = 0;

private:
    void* do_allocate(std::size_t size, std::size_t align) override {
        ++allocations;
        bytes += size;
        largest = std::max(largest, size);
        return std::pmr::new_delete_resource()->allocate(size, align);
    }

    void do_deallocate(void* p, std::size_t size, std::size_t align) override {
        std::pmr::new_delete_resource()->deallocate(p, size, align);
    }

    [[nodiscard]] bool do_is_equal(const memory_resource& other) const noexcept override {
        return this == &other;
    }
};

} // namespace

TEST_CASE("sse: the size limit gives one verdict however the bytes are split", "[net][sse]") {
    struct Case {
        Case(const char* n, std::string in, std::size_t m, std::optional<Code> w)
            : name(n), input(std::move(in)), max_event(m), want(w) {}

        const char* name;
        std::string input;
        std::size_t max_event;
        std::optional<Code> want;
    };

    std::string many_lines;
    for (int i = 0; i < 20; ++i) {
        many_lines += "data: 0123456789\n";
    }
    const std::vector<Case> cases = {
        {"a line at the limit", "data: 0123456789\n\n", 16, std::nullopt},
        {"a line one byte over", "data: 0123456789x\n\n", 16, Code::too_large},
        {"a line that never ends", "data: " + std::string(32, 'x'), 16, Code::too_large},
        {"two lines over together", "data: 0123456789\ndata: 0123456789\n\n", 16, Code::too_large},
        {"a comment over the limit", ": " + std::string(20, 'c') + "\n", 16, Code::too_large},
        {"many data lines", many_lines + "\n", 64, Code::too_large},
    };
    for (const auto& c : cases) {
        SECTION(c.name) {
            check_verdict_all_splits(c.input, c.max_event, c.want);
        }
    }
}

TEST_CASE("sse: edge cases parse the same at every chunk split", "[net][sse]") {
    struct Case {
        Case(const char* n, std::string_view in, std::vector<Ev> w)
            : name(n), input(in), want(std::move(w)) {}

        const char* name;
        std::string_view input;
        std::vector<Ev> want;
    };

    const std::vector<Case> cases = {
        {"single event", "data: hi\n\n", {{"message", "hi", ""}}},
        {"CRLF line ends", "event: a\r\ndata: x\r\n\r\n", {{"a", "x", ""}}},
        {"lone CR line ends", "event: a\rdata: x\r\r", {{"a", "x", ""}}},
        {"mixed line ends",
         "data: 1\r\n\ndata: 2\r\rdata: 3\n\r\n",
         {{"message", "1", ""}, {"message", "2", ""}, {"message", "3", ""}}},
        {"comments are skipped", ": keep-alive\n:\ndata: x\n: mid\n\n", {{"message", "x", ""}}},
        {"multi-line data joins with LF",
         "data: a\ndata: b\ndata:\ndata: c\n\n",
         {{"message", "a\nb\n\nc", ""}}},
        {"no space after colon", "data:x\n\n", {{"message", "x", ""}}},
        {"only one leading space is stripped", "data:  x \n\n", {{"message", " x ", ""}}},
        {"field without colon", "data\n\n", {{"message", "", ""}}},
        {"colon inside value", "data: {\"a\":1}\n\n", {{"message", "{\"a\":1}", ""}}},
        {"event without data is not dispatched and resets the type",
         "event: x\n\ndata: y\n\n",
         {{"message", "y", ""}}},
        {"blank lines alone dispatch nothing", "\n\n\r\n\r\r", {}},
        {"unknown fields and retry are ignored",
         "retry: 10\nfoo: bar\ndata: x\n\n",
         {{"message", "x", ""}}},
        {"id persists across events",
         "id: 7\ndata: a\n\ndata: b\n\n",
         {{"message", "a", "7"}, {"message", "b", "7"}}},
        {"id with NUL is ignored",
         "id: 1\ndata: a\n\nid: 2\0x\ndata: b\n\n"sv,
         {{"message", "a", "1"}, {"message", "b", "1"}}},
        {"missing final newline dispatches the last event",
         "data: a\n\ndata: [DONE]",
         {{"message", "a", ""}, {"message", "[DONE]", ""}}},
        {"missing final blank line dispatches the last event",
         "event: e\ndata: z\n",
         {{"e", "z", ""}}},
        {"trailing CR at end of stream", "data: q\r", {{"message", "q", ""}}},
        {"empty stream", "", {}},
        {"a leading UTF-8 BOM is skipped",
         "\xEF\xBB\xBF"
         "data: hi\n\n",
         {{"message", "hi", ""}}},
        {"only the first BOM is skipped",
         "\xEF\xBB\xBF\xEF\xBB\xBF"
         "data: a\n\ndata: b\n\n",
         {{"message", "b", ""}}},
        {"a BOM prefix that is not a BOM stays text",
         "\xEF"
         "data: a\n\ndata: b\n\n",
         {{"message", "b", ""}}},
    };
    for (const auto& c : cases) {
        SECTION(c.name) {
            check_all_splits(c.input, c.want);
        }
    }
}

TEST_CASE("sse: replayed provider fixtures", "[net][sse]") {
    SECTION("anthropic, CRLF, with a ping comment") {
        const auto text = read_fixture("anthropic_text.sse");
        const auto events = parse_pieces({text});
        REQUIRE(events.size() == 7);
        CHECK(events[0].event == "message_start");
        CHECK(events[2].data.find("\"text\":\"Hello\"") != std::string::npos);
        CHECK(events[6].event == "message_stop");
        check_all_splits(text, events);
    }
    SECTION("openai-chat tool call, ends without a newline") {
        const auto text = read_fixture("openai_tool_call.sse");
        const auto events = parse_pieces({text});
        REQUIRE(events.size() == 6);
        CHECK(events[2].data.find("\"name\":\"read\"") != std::string::npos);
        CHECK(events[5].data == "[DONE]");
        check_all_splits(text, events);
    }
}

TEST_CASE("sse: an event inside one chunk is a view into that chunk", "[net][sse]") {
    SseParser parser;
    const std::string chunk = "data: zero-copy\n\n";
    parser.feed(chunk);
    auto ev = parser.next();
    REQUIRE(ev.has_value());
    const auto& event = *ev;
    REQUIRE(event.has_value());
    const auto data = event.value_or(SseEvent{}).data;
    CHECK(data == "zero-copy");
    CHECK(data.data() >= chunk.data());
    CHECK(data.data() < chunk.data() + chunk.size());
}

TEST_CASE("sse: 10k events parse with zero allocations after warm-up", "[net][sse]") {
    std::string stream;
    for (int i = 0; i < 10'000; ++i) {
        if (i % 3 == 0) {
            stream += std::format("event: delta\r\ndata: {{\"i\":{}}}\r\ndata: more\r\n\r\n", i);
        } else {
            stream += std::format(": ping\ndata: {{\"text\":\"token {}\"}}\n\n", i);
        }
    }
    CountingResource memory;
    SseParser parser(&memory);
    std::size_t events = 0;
    std::size_t warm_allocations = 0;
    constexpr std::size_t kRead = 997; // odd size: lines split across reads
    for (std::size_t at = 0; at < stream.size(); at += kRead) {
        parser.feed(std::string_view(stream).substr(at, kRead));
        for (;;) {
            auto ev = parser.next();
            REQUIRE(ev.has_value());
            if (!*ev) {
                break;
            }
            ++events;
            if (events == 100) {
                warm_allocations = memory.allocations;
            }
        }
    }
    auto last = parser.finish();
    REQUIRE(last.has_value());
    CHECK_FALSE(last->has_value());
    CHECK(events == 10'000);
    CHECK(memory.allocations == warm_allocations);
}

TEST_CASE("sse: a long line in many pieces is copied once", "[net][sse]") {
    // The last event of a reply holds all of it again, a data line of up to a megabyte.
    const std::string value(1'000'000, 'x');
    const std::string stream = "data: " + value + "\n\n";
    CountingResource memory;
    SseParser parser(&memory);
    std::size_t seen = 0;
    constexpr std::size_t kRead = 1400;
    for (std::size_t at = 0; at < stream.size(); at += kRead) {
        parser.feed(std::string_view(stream).substr(at, kRead));
        auto ev = parser.next();
        REQUIRE(ev.has_value());
        if (const auto& event = *ev) {
            ++seen;
            CHECK(event->data == value);
        }
    }
    CHECK(seen == 1);
    // One buffer that doubles as it grows: what came before its last size is no more than that.
    CHECK(memory.bytes < 2 * memory.largest + 1024);
}

TEST_CASE("sse: random bytes at random splits parse like one chunk", "[net][sse]") {
    // In-gate fuzzing: no CMake target for libFuzzer exists, so a seeded generator drives
    // the same property: chunking never changes the events, and nothing crashes.
    std::mt19937 rng(20261214);
    constexpr std::string_view kAlphabet = "data:event:id: \r\n\n\nxyz{}\"0";
    for (int round = 0; round < 300; ++round) {
        std::string input(rng() % 200, '\0');
        for (auto& c : input) {
            c = (rng() % 8 == 0) ? static_cast<char>(rng() % 256)
                                 : kAlphabet[rng() % kAlphabet.size()];
        }
        std::vector<std::string_view> pieces;
        for (std::size_t at = 0; at < input.size();) {
            const std::size_t n = 1 + (rng() % 17);
            pieces.push_back(std::string_view(input).substr(at, n));
            at += n;
        }
        INFO("round " << round);
        CHECK(parse_pieces(pieces) == parse_pieces({input}));
    }
}

TEST_CASE("sse: every SIMD implementation parses like the scalar reference", "[net][sse]") {
    // Long lines, so the line scan runs whole vectors and not only its tail.
    std::mt19937 rng(20261215);
    constexpr std::string_view kText = "data:event:id: xyz{}\"0abcdefghijklmnop";
    constexpr std::string_view kEol = "\r\n\n";
    std::vector<std::string> inputs;
    for (int round = 0; round < 40; ++round) {
        std::string input(rng() % 3000, '\0');
        for (auto& c : input) {
            c = (rng() % 40 == 0) ? kEol[rng() % kEol.size()] : kText[rng() % kText.size()];
        }
        inputs.push_back(std::move(input));
    }
    std::vector<std::vector<Ev>> want;
    {
        const lol::test::ScopedImplementation scalar("scalar");
        for (const auto& input : inputs) {
            want.push_back(parse_pieces({input}));
        }
    }
    for (const auto& name : lol::simd::implementations()) {
        INFO(name);
        const lol::test::ScopedImplementation use(name);
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            const std::string_view input = inputs[i];
            const auto cut = input.size() / 3;
            CHECK(parse_pieces({input}) == want[i]);
            CHECK(parse_pieces({input.substr(0, cut), input.substr(cut)}) == want[i]);
        }
    }
}
