#include "lol/provider/provider.hpp"

#include "lol/net/sse.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <format>
#include <memory_resource>
#include <optional>
#include <utility>

namespace lol::provider {

namespace {

constexpr std::size_t kTurnArenaBytes = std::size_t{64} << 10U;

// Text, thinking and argument bytes one turn may produce. The SSE parser caps each event; this
// caps their sum, so a provider that never stops cannot grow the message until memory runs out.
constexpr std::size_t kMaxTurnBytes = std::size_t{32} << 20U;

// What an event makes the assembler keep. A tool call costs its id and name plus a fixed record,
// so a stream of empty calls cannot grow without bound either.
std::size_t payload_bytes(const StreamEvent& event) {
    constexpr std::size_t kCallRecord = 128;
    if (const auto* e = std::get_if<ToolCallStart>(&event)) {
        return kCallRecord + e->id.size() + e->name.size();
    }
    if (const auto* e = std::get_if<TextDelta>(&event)) {
        return e->text.size();
    }
    if (const auto* e = std::get_if<ThinkingDelta>(&event)) {
        return e->text.size() + e->signature.size();
    }
    if (const auto* e = std::get_if<ToolCallArgsDelta>(&event)) {
        return e->json_fragment.size();
    }
    return 0;
}

// Forwards to the caller and the assembler, and remembers what the router must know: whether
// output started, the first in-stream error, and whether the turn outgrew kMaxTurnBytes (then
// nothing more is forwarded and reading stops).
class TurnSink final : public EventSink {
public:
    TurnSink(EventSink& caller, Assembler& assembler, const Endpoint& endpoint)
        : caller_(caller), assembler_(assembler), endpoint_(endpoint) {}

    void on_event(const StreamEvent& event) override {
        if (over_budget_) {
            return;
        }
        bytes_ += payload_bytes(event);
        if (bytes_ > kMaxTurnBytes) {
            over_budget_ = true;
            return;
        }
        if (is_output(event)) {
            output_started_ = true;
        }
        if (const auto* e = std::get_if<ProviderError>(&event)) {
            // An error event may echo the key: the caller only ever sees it redacted.
            auto body = redact(std::string{e->body}, endpoint_);
            const StreamEvent safe = ProviderError{.status = e->status, .body = body};
            caller_.on_event(safe);
            assembler_.on_event(safe);
            if (!error_) {
                error_ = std::pair{e->status, std::move(body)};
            }
            return;
        }
        caller_.on_event(event);
        assembler_.on_event(event);
    }

    [[nodiscard]] bool output_started() const { return output_started_; }

    [[nodiscard]] std::size_t bytes() const { return bytes_; }

    [[nodiscard]] bool over_budget() const { return over_budget_; }

    [[nodiscard]] const std::optional<std::pair<int, std::string>>& error() const { return error_; }

private:
    EventSink& caller_;
    Assembler& assembler_;
    const Endpoint& endpoint_;
    bool output_started_ = false;
    bool over_budget_ = false;
    std::size_t bytes_ = 0;
    std::optional<std::pair<int, std::string>> error_{};
};

// Tokens of `bytes` of text, on the high side: English runs at four bytes a token, code at three.
std::int64_t tokens_in(std::size_t bytes) {
    return static_cast<std::int64_t>(bytes / 3) + 1;
}

std::int64_t tokens_in(const Request& request) {
    constexpr std::int64_t kPicture = 2000; // what one costs, however many bytes it has
    std::size_t bytes = request.system.size();
    std::int64_t pictures = 0;
    for (const auto& tool : request.tools) {
        bytes +=
            tool.name.size() + tool.description.size() + boost::json::serialize(tool.schema).size();
    }
    for (const auto& message : request.messages) {
        for (const auto& part : message.parts) {
            if (const auto* text = std::get_if<Text>(&part)) {
                bytes += text->text.size();
            } else if (const auto* thinking = std::get_if<Thinking>(&part)) {
                bytes += thinking->text.size();
            } else if (const auto* call = std::get_if<ToolCall>(&part)) {
                bytes += call->name.size() + boost::json::serialize(call->args).size();
            } else if (const auto* result = std::get_if<ToolResult>(&part)) {
                bytes += result->content.size();
            } else {
                ++pictures;
            }
        }
    }
    return tokens_in(bytes) + (pictures * kPicture);
}

// A reply cut off: the provider may bill what it read and wrote, and says little or nothing.
Usage at_most(const Usage& reported, const Request& request, std::size_t received) {
    auto most = reported;
    if (reported.in + reported.cache_read + reported.cache_write == 0) {
        most.in = tokens_in(request);
    }
    most.out = std::max(reported.out, tokens_in(received));
    return most;
}

bool is_2xx(unsigned status) {
    return status >= 200 && status < 300;
}

} // namespace

std::string quirks_cache_key(std::string_view host) {
    return "quirks:" + std::string{host};
}

Provider::Provider(Endpoint endpoint, ProviderDeps deps)
    : name_(endpoint.name)
    , profile_(endpoint.profile)
    , dialect_(endpoint.dialect)
    , deps_(deps)
    , endpoint_(std::move(endpoint)) {
    if (deps_.cache == nullptr) {
        return;
    }
    if (const auto cached = deps_.cache->get(quirks_cache_key(host_of(endpoint_.base_url)))) {
        boost::system::error_code ec{};
        const auto json = boost::json::parse(*cached, ec);
        if (!ec) {
            if (auto learned = quirks_from_json(json, endpoint_.quirks)) {
                endpoint_.quirks = *learned;
            }
        }
    }
}

Endpoint Provider::endpoint() const {
    const std::scoped_lock lock(mutex_);
    return endpoint_;
}

void Provider::set_key(std::string key) {
    const std::scoped_lock lock(mutex_);
    endpoint_.key = std::move(key);
}

bool Provider::learn(std::string_view body, const Quirks& tried) {
    const std::scoped_lock lock(mutex_);
    if (endpoint_.quirks != tried) {
        return true; // another turn already learned from this 400: re-send with what it found
    }
    if (!learn_from_400(body, endpoint_.quirks)) {
        return false;
    }
    // Persisted under the lock, so an older snapshot can never overwrite a newer one.
    if (deps_.cache != nullptr) {
        deps_.cache->put(quirks_cache_key(host_of(endpoint_.base_url)),
                         boost::json::serialize(to_json(endpoint_.quirks)));
    }
    return true;
}

boost::asio::awaitable<std::expected<Message, Error>> Provider::stream(const Request& request,
                                                                       EventSink& sink) {
    // Quirk learning is the only re-send: the first 400 that names a parameter flips its flag.
    constexpr int kAttempts = 2;
    for (int attempt = 1;; ++attempt) {
        const Endpoint endpoint = this->endpoint();
        Error base{.provider = name_, .model = request.model};
        if (auto safe = check_endpoint(endpoint); !safe) {
            co_return std::unexpected(std::move(safe.error()));
        }

        std::pmr::monotonic_buffer_resource arena(kTurnArenaBytes);
        net::SseParser parser(&arena);
        auto decoder = make_decoder(dialect_);
        Assembler assembler{};
        TurnSink turn(sink, assembler, endpoint);
        std::optional<std::string> parse_error{};

        const auto drain = [&](auto&& pull) {
            while (true) {
                auto next = pull();
                if (!next) {
                    parse_error = next.error().message;
                    return false;
                }
                if (!*next) {
                    return true;
                }
                decoder->on_event((*next)->event, (*next)->data, turn);
                if (turn.error() || turn.over_budget()) {
                    return false; // an error event or a runaway turn ends it; stop reading
                }
            }
        };

        auto response = co_await deps_.transport.stream(
            encode(endpoint, request), [&](std::span<const char> chunk) {
                parser.feed(std::string_view{chunk.data(), chunk.size()});
                return drain([&] { return parser.next(); });
            });

        const auto note_output = [&] {
            base.output_started = turn.output_started();
            base.usage = assembler.usage();
            if (base.output_started) {
                base.at_most = at_most(base.usage, request, turn.bytes());
            }
        };
        if (!response) {
            base.kind = response.error().code == net::Code::cancelled ? ErrorKind::cancelled
                                                                      : ErrorKind::transport;
            base.message = response.error().message;
            note_output();
            co_return std::unexpected(std::move(base));
        }
        if (deps_.gauge != nullptr && deps_.clock != nullptr) {
            if (auto reading =
                    reading_from_rate_limit_headers(response->headers, deps_.clock->now())) {
                deps_.gauge->update(name_, std::move(*reading));
            }
        }
        if (!is_2xx(response->status)) {
            if (response->status == 400 && attempt < kAttempts && dialect_ != Dialect::anthropic &&
                learn(response->body, endpoint.quirks)) {
                continue;
            }
            base.kind = ErrorKind::http;
            base.status = static_cast<int>(response->status);
            base.body = redact(std::move(response->body), endpoint);
            base.headers = decision_headers(std::move(response->headers), endpoint);
            co_return std::unexpected(std::move(base));
        }
        if (turn.over_budget()) {
            base.kind = ErrorKind::stream;
            note_output();
            base.message = std::format("turn output over {} MiB", kMaxTurnBytes >> 20U);
            co_return std::unexpected(std::move(base));
        }
        if (!turn.error() && !parse_error) {
            drain([&] { return parser.finish(); });
            decoder->finish(turn);
        }
        note_output();
        base.headers = decision_headers(std::move(response->headers), endpoint);
        if (parse_error) {
            base.kind = ErrorKind::stream;
            base.message = *parse_error;
            co_return std::unexpected(std::move(base));
        }
        if (const auto& e = turn.error()) {
            base.kind = ErrorKind::stream;
            base.status = e->first;
            base.message = e->first == 0 ? "malformed stream event" : "error event in stream";
            base.body = e->second; // redacted when the event arrived
            co_return std::unexpected(std::move(base));
        }
        if (!assembler.stopped()) {
            base.kind = ErrorKind::truncated;
            base.message = "stream ended before the model stopped";
            co_return std::unexpected(std::move(base));
        }
        Message message = assembler.take();
        message.model = request.model;
        message.provider = name_;
        co_return message;
    }
}

} // namespace lol::provider
