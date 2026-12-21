#include "lol/provider/provider.hpp"

#include "lol/net/sse.hpp"
#include "lol/provider/dialect_util.hpp"
#include "lol/provider/json_util.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <format>
#include <map>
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
    std::size_t bytes = request.system.size() + request.system_tail.size();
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

// What a 200 that is no event stream keeps of its body to say why.
constexpr std::size_t kHeadBytes = std::size_t{64} << 10U;

// A payload a stream can end on: `[DONE]`, or whole JSON. Anything else was cut mid-line.
bool whole_payload(std::string_view data) {
    if (data == "[DONE]") {
        return true;
    }
    boost::system::error_code ec{};
    (void)boost::json::parse(data, ec);
    return !ec;
}

// The error a 2xx body that is no SSE stands for: its JSON `error` mapped like one in a stream
// (status from its code, else its type), else `broken` with its first line and content type.
void not_a_stream(std::string_view head,
                  std::string_view type,
                  const Endpoint& endpoint,
                  Error& error) {
    boost::system::error_code ec{};
    const auto json = boost::json::parse(head, ec);
    const auto* o = ec ? nullptr : json.if_object();
    if (const auto* e = o != nullptr ? o->if_contains("error") : nullptr; e != nullptr) {
        int status = 0;
        if (const auto* inner = e->if_object()) {
            const auto code = json::int_at(*inner, "code");
            if (code && *code >= 400 && *code < 600) {
                status = static_cast<int>(*code);
            } else {
                status = detail::status_for_error_type(json::string_at(*inner, "code"));
                if (status == 400) {
                    status = detail::status_for_error_type(json::string_at(*inner, "type"));
                }
            }
        } else {
            status = 400;
        }
        error.kind = ErrorKind::stream;
        error.status = status;
        error.message = "error in a 200 reply";
        error.body = redact(std::string{head}, endpoint);
        return;
    }
    auto line = head.substr(0, std::min(head.find_first_of("\r\n"), std::size_t{200}));
    error.kind = ErrorKind::broken;
    error.message =
        redact(std::format("the reply is no event stream ({}): {}", type, line), endpoint);
}

} // namespace

std::string quirks_cache_key(std::string_view host, std::string_view model) {
    return std::format("quirks:v2:{}:{}", host, model);
}

namespace {

constexpr std::string_view kAdaptive = "adaptive";
constexpr std::string_view kBudget = "budget";

} // namespace

Provider::Provider(Endpoint endpoint, ProviderDeps deps)
    : name_(endpoint.name)
    , profile_(endpoint.profile)
    , dialect_(endpoint.dialect)
    , deps_(deps)
    , endpoint_(std::move(endpoint)) {
}

Endpoint Provider::endpoint() const {
    const std::scoped_lock lock(mutex_);
    return endpoint_;
}

void Provider::set_key(std::string key) {
    const std::scoped_lock lock(mutex_);
    endpoint_.key = std::move(key);
}

SystemTime Provider::now() const {
    return deps_.clock != nullptr ? deps_.clock->now() : std::chrono::system_clock::now();
}

Provider::Learned& Provider::learned_for(std::string_view model) {
    if (const auto it = learned_.find(model); it != learned_.end()) {
        return it->second;
    }
    Learned learned{.quirks = endpoint_.quirks};
    if (deps_.cache != nullptr) {
        // What a week-old 400 taught may no longer hold: the host's defaults come back.
        const auto cached = deps_.cache->get(quirks_cache_key(host_of(endpoint_.base_url), model));
        boost::system::error_code ec{};
        const auto json = cached ? boost::json::parse(*cached, ec) : boost::json::value{};
        const auto* o = cached && !ec ? json.if_object() : nullptr;
        const auto at = o != nullptr ? json::int_at(*o, "at") : std::nullopt;
        const auto age = at ? now() - SystemTime{std::chrono::seconds{*at}} : kLearnedLife;
        if (o != nullptr && age < kLearnedLife) {
            if (const auto* quirks = o->if_contains("quirks")) {
                learned.quirks =
                    quirks_from_json(*quirks, endpoint_.quirks).value_or(learned.quirks);
            }
            const auto form = json::string_at(*o, "thinking");
            if (form == kAdaptive || form == kBudget) {
                learned.thinking =
                    form == kAdaptive ? ThinkingForm::adaptive : ThinkingForm::budget;
            }
        }
    }
    return learned_.emplace(std::string{model}, learned).first->second;
}

Endpoint Provider::endpoint_for(std::string_view model) {
    const std::scoped_lock lock(mutex_);
    Endpoint endpoint = endpoint_;
    const auto& learned = learned_for(model);
    endpoint.quirks = learned.quirks;
    endpoint.thinking = learned.thinking;
    return endpoint;
}

Quirks Provider::quirks_for(std::string_view model) {
    return endpoint_for(model).quirks;
}

void Provider::remember(std::string_view model, const Learned& learned) {
    if (deps_.cache == nullptr) {
        return;
    }
    boost::json::object o{
        {"at", std::chrono::duration_cast<std::chrono::seconds>(now().time_since_epoch()).count()},
        {"quirks", to_json(learned.quirks)}};
    if (learned.thinking) {
        o["thinking"] = *learned.thinking == ThinkingForm::adaptive ? kAdaptive : kBudget;
    }
    // Under the lock, so an older snapshot can never overwrite a newer one.
    deps_.cache->put(quirks_cache_key(host_of(endpoint_.base_url), model),
                     boost::json::serialize(o));
}

bool Provider::learn(std::string_view body,
                     std::string_view sent,
                     const Endpoint& tried,
                     const Request& request) {
    const std::scoped_lock lock(mutex_);
    auto& learned = learned_for(request.model);
    if (dialect_ == Dialect::anthropic) {
        if (auto wanted = thinking_form_from_400(body, thinking_form(tried, request))) {
            learned.thinking = wanted;
        } else if (learned.quirks.cache_ttl && body.contains("ttl") && sent.contains("\"ttl\"")) {
            learned.quirks.cache_ttl = false; // a host that takes only five-minute marks
        } else {
            return false;
        }
    } else {
        if (learned.quirks != tried.quirks) {
            return true; // another turn already learned from this 400: re-send with what it found
        }
        if (!learn_from_400(body, sent, learned.quirks)) {
            return false;
        }
    }
    remember(request.model, learned);
    return true;
}

boost::asio::awaitable<std::expected<Message, Error>> Provider::stream(const Request& request,
                                                                       EventSink& sink) {
    // Learning is the only re-send: the first 400 that names a parameter flips its flag, or (in
    // the Anthropic format) names the other thinking form.
    constexpr int kAttempts = 2;
    for (int attempt = 1;; ++attempt) {
        const Endpoint endpoint = endpoint_for(request.model);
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
        bool any_event = false;
        std::string head{}; // the body's start while no event came: what a 200 that is no SSE said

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
                any_event = true;
                decoder->on_event((*next)->event, (*next)->data, turn);
                if (turn.error() || turn.over_budget() || decoder->done()) {
                    // An error event or a runaway turn ends it; after the dialect's last event
                    // nothing more is read, so a failing read cannot cost a whole reply.
                    return false;
                }
            }
        };

        auto response = co_await deps_.transport.stream(
            encode(endpoint, request), [&](std::span<const char> chunk) {
                const std::string_view bytes{chunk.data(), chunk.size()};
                if (!any_event && head.size() < kHeadBytes) {
                    head.append(bytes.substr(0, kHeadBytes - head.size()));
                }
                parser.feed(bytes);
                return drain([&] { return parser.next(); });
            });
        const bool whole = decoder->done() && assembler.stopped() && !turn.error();

        const auto note_output = [&] {
            base.output_started = turn.output_started();
            base.usage = assembler.usage();
            if (base.output_started) {
                base.at_most = at_most(base.usage, request, turn.bytes());
            }
        };
        if (!response && !whole) {
            base.kind = kind_of(response.error().code);
            base.message = response.error().message;
            note_output();
            co_return std::unexpected(std::move(base));
        }
        if (!response) { // failed after the reply was whole: it is kept, not paid for again
            Message message = assembler.take();
            message.model = request.model;
            message.provider = name_;
            co_return message;
        }
        if (deps_.gauge != nullptr && deps_.clock != nullptr) {
            if (auto reading =
                    reading_from_rate_limit_headers(response->headers, deps_.clock->now())) {
                deps_.gauge->update(name_, std::move(*reading));
            }
        }
        if (!is_2xx(response->status)) {
            base.kind = ErrorKind::http;
            base.status = static_cast<int>(response->status);
            if (base.status == 400 || base.status == 413 || base.status == 422) {
                // What was sent is encoded once more, on this rare path only: a 400 teaches only
                // about a parameter lol sent, never about one it merely mentions, and a refusal
                // that names a picture's place names it in what was sent.
                const auto sent = encode(endpoint, request).body;
                if (base.status == 400 && attempt < kAttempts &&
                    learn(response->body, sent, endpoint, request)) {
                    continue;
                }
                base.image = named_image(response->body, sent);
            }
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
        if (!turn.error() && !parse_error && !decoder->done()) {
            // The body's end. A last line cut short is a cut reply (asked again), not a broken
            // provider: its event is no whole payload, so it is not decoded.
            // An event over the size limit at the very end is a cut reply too.
            // A record cut short is a stream all the same, the first one too: truncated, never
            // a body that is no stream.
            const auto event = parser.finish().value_or(std::nullopt);
            if (event) {
                any_event = true;
                if (whole_payload(event->data)) {
                    decoder->on_event(event->event, event->data, turn);
                }
            }
            decoder->finish(turn);
        }
        note_output();
        // Read before the headers move into the error: a 200 that is no stream names its type.
        const std::string content_type =
            any_event ? std::string{}
                      : std::string{response->header("content-type").value_or("no content type")};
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
        if (!any_event && !head.empty()) {
            // A 200 whose body is no event stream: a JSON error (a gateway out of credit), a login
            // page. Asking again gets the same.
            not_a_stream(head, content_type, endpoint, base);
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
