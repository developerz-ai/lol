#pragma once

// In-process doubles for provider tests: a scripted Transport that replays recorded fixtures in
// small chunks, a fake clock whose sleeps only advance time, an in-memory KvCache, a sink that
// records events, and a runner for one coroutine. No sockets, no sleeps, no files written.

#include "lol/net/error.hpp"
#include "lol/net/https_client.hpp"
#include "lol/net/sse.hpp"
#include "lol/provider/dialect.hpp"
#include "lol/provider/events.hpp"
#include "lol/provider/seams.hpp"

#include "support/net_fakes.hpp"
#include "support/strict_wire.hpp"

#include <boost/asio/io_context.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace lol::provider::testing {

// The value of an optional the test expects to be set. Throws (Catch reports a failed
// test) instead of dereferencing an empty one; a plain throw is also what lets
// clang-tidy's unchecked-optional-access see the check.
template <typename T>
const T& must(const std::optional<T>& value) {
    if (!value) {
        throw std::logic_error("expected a value, got nullopt");
    }
    return *value;
}

inline std::filesystem::path fixture_dir() {
    return std::filesystem::path(LOL_SOURCE_DIR) / "tests" / "fixtures" / "sse";
}

inline std::string read_file(const std::filesystem::path& path) {
    const std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("missing fixture " + path.string());
    }
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

// net's types are aggregates without member defaults: build them field by field.
inline net::Response
response(unsigned status, std::string body, std::vector<net::Header> headers = {}) {
    net::Response r;
    r.status = status;
    r.body = std::move(body);
    r.headers = std::move(headers);
    return r;
}

inline net::Error net_error(net::Code code, std::string message) {
    net::Error e{code, std::move(message), {}};
    return e;
}

// `<provider>/<name>.sse` is a 200 SSE body; `<provider>/<name>.http` is a raw response:
// status line, headers, blank line, body.
inline net::Response fixture(std::string_view relative) {
    const auto path = fixture_dir() / relative;
    auto text = read_file(path);
    if (path.extension() == ".sse") {
        return response(200, std::move(text), {{"content-type", "text/event-stream"}});
    }
    net::Response r;
    const auto head_end = text.find("\r\n\r\n");
    if (head_end == std::string::npos || !text.starts_with("HTTP/1.1 ")) {
        throw std::runtime_error("bad .http fixture " + path.string());
    }
    const std::string_view head(text.data(), head_end);
    r.status = static_cast<unsigned>(std::stoi(std::string{head.substr(9, 3)}));
    std::size_t pos = head.find("\r\n");
    while (pos != std::string_view::npos && pos < head.size()) {
        const auto next = head.find("\r\n", pos + 2);
        const auto line =
            head.substr(pos + 2, next == std::string_view::npos ? next : next - pos - 2);
        if (const auto colon = line.find(':'); colon != std::string_view::npos) {
            r.headers.push_back(
                {std::string{line.substr(0, colon)}, std::string{line.substr(colon + 2)}});
        }
        pos = next;
    }
    r.body = text.substr(head_end + 4);
    return r;
}

// A scripted Transport: each call takes the next reply. Streams deliver the body in
// `chunk_size`-byte pieces, so every test also exercises events split across reads.
// Strict: a model call the vendor would refuse (tests/support/strict_wire.hpp) gets the
// vendor's 400 and leaves the script as it was.
class FakeTransport final : public Transport {
public:
    using Reply = std::variant<net::Response, net::Error>;

    std::size_t chunk_size = 7;
    std::vector<net::Request> requests; // what lol sent, in order

    void push(net::Response response) { replies_.emplace_back(std::move(response)); }

    void push(net::Error error) { replies_.emplace_back(std::move(error)); }

    void push_fixture(std::string_view relative) { push(fixture(relative)); }

    [[nodiscard]] std::size_t pending() const { return replies_.size(); }

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    request(net::Request request) override {
        auto reply = next(std::move(request));
        if (auto* error = std::get_if<net::Error>(&reply)) {
            co_return std::unexpected(std::move(*error));
        }
        co_return std::get<net::Response>(std::move(reply));
    }

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    stream(net::Request request, net::OnChunk on_chunk) override {
        auto reply = next(std::move(request));
        if (auto* error = std::get_if<net::Error>(&reply)) {
            co_return std::unexpected(std::move(*error));
        }
        auto response = std::get<net::Response>(std::move(reply));
        if (response.status < 200 || response.status >= 300) {
            co_return response;
        }
        const std::string body = std::move(response.body);
        response.body.clear();
        for (std::size_t at = 0; at < body.size(); at += chunk_size) {
            const auto n = std::min(chunk_size, body.size() - at);
            if (on_chunk(std::span<const char>(body.data() + at, n)) != net::Next::more) {
                break;
            }
        }
        co_return response;
    }

private:
    Reply next(net::Request request) {
        const auto wire = request.method == net::Method::post
                              ? ::lol::test::strict::wire_of("POST", request.url)
                              : std::nullopt;
        auto refusal = wire ? ::lol::test::strict::check(*wire, request.body) : std::nullopt;
        requests.push_back(std::move(request));
        if (refusal) {
            return response(static_cast<unsigned>(refusal->status),
                            std::move(refusal->body),
                            {{"content-type", "application/json"}});
        }
        if (replies_.empty()) {
            return net_error(net::Code::connect, "fake: no scripted reply");
        }
        auto reply = std::move(replies_.front());
        replies_.pop_front();
        return reply;
    }

    std::deque<Reply> replies_;
};

// now() is set by the test; sleep_for() records the wait and moves time forward.
class FakeClock final : public Clock {
public:
    explicit FakeClock(SystemTime start = SystemTime{std::chrono::sys_days{std::chrono::year{2026} /
                                                                           12 / 14}} +
                                          std::chrono::hours{12})
        : now_(start) {}

    std::vector<std::chrono::milliseconds> sleeps;
    // The sleep with this index (from 0) and every later one is cut short, as an Esc would.
    std::size_t cancel_from = std::numeric_limits<std::size_t>::max();

    [[nodiscard]] SystemTime now() const override { return now_; }

    void advance(std::chrono::milliseconds d) { now_ += d; }

    boost::asio::awaitable<bool> sleep_for(std::chrono::milliseconds duration) override {
        if (sleeps.size() >= cancel_from) {
            co_return false;
        }
        sleeps.push_back(duration);
        now_ += duration;
        co_return true;
    }

private:
    SystemTime now_;
};

// What a gateway that lost its upstream sends: a comment every 15 s and nothing else, until whoever
// reads it hangs up. How long that took; a day is the most.
inline std::chrono::minutes hold_the_line(FakeClock& clock, const net::OnChunk& on_chunk) {
    constexpr std::string_view kComment = ": keep-alive\n\n";
    const auto began = clock.now();
    do {
        clock.advance(std::chrono::seconds{15});
    } while (clock.now() - began < std::chrono::hours{24} &&
             on_chunk(std::span<const char>(kComment)) == net::Next::more);
    return std::chrono::duration_cast<std::chrono::minutes>(clock.now() - began);
}

// Such a gateway, for its next `silent` calls; to those after them it answers.
class SilentTransport final : public Transport {
public:
    explicit SilentTransport(FakeClock& clock) : clock_(clock) {}

    std::size_t silent = std::numeric_limits<std::size_t>::max();
    std::string before{};                   // what comes ahead of the silence
    std::vector<std::chrono::minutes> held; // how long lol listened to each of them
    std::size_t answered = 0;

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    request(net::Request /*request*/) override {
        co_return std::unexpected(net_error(net::Code::connect, "unused"));
    }

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    stream(net::Request /*request*/, net::OnChunk on_chunk) override {
        if (silent > 0) {
            --silent;
            if (!before.empty()) {
                (void)on_chunk(std::span<const char>(before));
            }
            held.push_back(hold_the_line(clock_, on_chunk));
        } else {
            ++answered;
            (void)on_chunk(std::span<const char>(fixture("openrouter/text.sse").body));
        }
        co_return response(200, "", {{"content-type", "text/event-stream"}});
    }

private:
    FakeClock& clock_;
};

class MemoryKv final : public KvCache {
public:
    std::map<std::string, std::string, std::less<>> values;

    [[nodiscard]] std::optional<std::string> get(std::string_view key) override {
        const auto it = values.find(key);
        return it != values.end() ? std::optional{it->second} : std::nullopt;
    }

    void put(std::string_view key, std::string_view value) override {
        values.insert_or_assign(std::string{key}, std::string{value});
    }

    [[nodiscard]] bool replace_if(std::string_view key,
                                  const std::optional<std::string>& expected,
                                  std::string_view value) override {
        if (get(key) != expected) {
            return false;
        }
        put(key, value);
        return true;
    }
};

// Records events as readable lines: "text:Hello", "tool_start:id:name", "stop:tool_use", …
class RecordingSink final : public EventSink {
public:
    std::vector<std::string> lines;

    void on_restart() override { lines.emplace_back("restart"); }

    void on_event(const StreamEvent& event) override {
        lines.push_back(std::visit(
            [](const auto& e) -> std::string {
                using T = std::decay_t<decltype(e)>;
                if constexpr (std::is_same_v<T, TextDelta>) {
                    return std::format("text:{}", e.text);
                } else if constexpr (std::is_same_v<T, ThinkingDelta>) {
                    return std::format(
                        "thinking:{}:{}{}", e.text, e.signature, e.redacted ? ":redacted" : "");
                } else if constexpr (std::is_same_v<T, ToolCallStart>) {
                    return std::format("tool_start:{}:{}", e.id, e.name);
                } else if constexpr (std::is_same_v<T, ToolCallArgsDelta>) {
                    return std::format("tool_args:{}:{}", e.id, e.json_fragment);
                } else if constexpr (std::is_same_v<T, ToolCallEnd>) {
                    return std::format("tool_end:{}", e.id);
                } else if constexpr (std::is_same_v<T, Stop>) {
                    return std::format("stop:{}", to_string(e.reason));
                } else if constexpr (std::is_same_v<T, UsageEvent>) {
                    return std::format("usage:{}/{}/{}/{}",
                                       e.usage.in,
                                       e.usage.out,
                                       e.usage.cache_read,
                                       e.usage.cache_write);
                } else {
                    return std::format("error:{}", e.status);
                }
            },
            event));
    }

    [[nodiscard]] bool has(std::string_view line) const {
        return std::ranges::find(lines, line) != lines.end();
    }
};

// Feeds a recorded .sse body through the net SSE parser and one dialect decoder; returns the
// events as RecordingSink lines.
inline std::vector<std::string> decode_fixture(Dialect dialect, std::string_view relative) {
    const auto response = fixture(relative);
    auto decoder = make_decoder(dialect);
    RecordingSink sink;
    net::SseParser parser;
    parser.feed(std::string_view{response.body});
    const auto pump = [&](auto&& pull) {
        while (true) {
            auto next = pull();
            if (!next) {
                throw std::runtime_error("SSE parse failed in " + std::string{relative});
            }
            if (!*next) {
                return;
            }
            decoder->on_event((*next)->event, (*next)->data, sink);
        }
    };
    pump([&] { return parser.next(); });
    pump([&] { return parser.finish(); });
    decoder->finish(sink);
    return sink.lines;
}

// Runs one coroutine to completion on a private io_context and returns its value.
template <typename T>
T run(boost::asio::awaitable<T> task) {
    boost::asio::io_context io;
    return lol::test::net::run(io, std::move(task));
}

} // namespace lol::provider::testing
