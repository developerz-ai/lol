#include "lol/provider/provider.hpp"

#include "lol/net/sse.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <memory_resource>
#include <optional>
#include <utility>

namespace lol::provider {

namespace {

constexpr std::size_t kTurnArenaBytes = std::size_t{64} << 10U;

// Forwards to the caller and the assembler, and remembers what the router must know: whether
// output started and the first in-stream error.
class TurnSink final : public EventSink {
public:
    TurnSink(EventSink& caller, Assembler& assembler) : caller_(caller), assembler_(assembler) {}

    void on_event(const StreamEvent& event) override {
        if (is_output(event)) {
            output_started_ = true;
        }
        if (const auto* e = std::get_if<ProviderError>(&event); e != nullptr && !error_) {
            error_ = std::pair{e->status, std::string{e->body}};
        }
        caller_.on_event(event);
        assembler_.on_event(event);
    }

    [[nodiscard]] bool output_started() const { return output_started_; }

    [[nodiscard]] const std::optional<std::pair<int, std::string>>& error() const { return error_; }

private:
    EventSink& caller_;
    Assembler& assembler_;
    bool output_started_ = false;
    std::optional<std::pair<int, std::string>> error_{};
};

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

bool Provider::learn(std::string_view body) {
    std::string snapshot{};
    std::string host{};
    {
        const std::scoped_lock lock(mutex_);
        if (!learn_from_400(body, endpoint_.quirks)) {
            return false;
        }
        snapshot = boost::json::serialize(to_json(endpoint_.quirks));
        host = host_of(endpoint_.base_url);
    }
    if (deps_.cache != nullptr) {
        deps_.cache->put(quirks_cache_key(host), snapshot);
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

        std::pmr::monotonic_buffer_resource arena(kTurnArenaBytes);
        net::SseParser parser(&arena);
        auto decoder = make_decoder(dialect_);
        Assembler assembler{};
        TurnSink turn(sink, assembler);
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
                if (turn.error()) {
                    return false; // an error event ends the turn; stop reading
                }
            }
        };

        auto response = co_await deps_.transport.stream(
            encode(endpoint, request), [&](std::span<const char> chunk) {
                parser.feed(std::string_view{chunk.data(), chunk.size()});
                return drain([&] { return parser.next(); });
            });

        if (!response) {
            base.kind = response.error().code == net::Code::cancelled ? ErrorKind::cancelled
                                                                      : ErrorKind::transport;
            base.message = response.error().message;
            base.output_started = turn.output_started();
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
                learn(response->body)) {
                continue;
            }
            base.kind = ErrorKind::http;
            base.status = static_cast<int>(response->status);
            base.body = std::move(response->body);
            base.headers = std::move(response->headers);
            co_return std::unexpected(std::move(base));
        }
        if (!turn.error() && !parse_error) {
            drain([&] { return parser.finish(); });
            decoder->finish(turn);
        }
        base.output_started = turn.output_started();
        base.headers = std::move(response->headers);
        if (parse_error) {
            base.kind = ErrorKind::stream;
            base.message = *parse_error;
            co_return std::unexpected(std::move(base));
        }
        if (const auto& e = turn.error()) {
            base.kind = ErrorKind::stream;
            base.status = e->first;
            base.message = e->first == 0 ? "malformed stream event" : "error event in stream";
            base.body = e->second;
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
