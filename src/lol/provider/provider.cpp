#include "lol/provider/provider.hpp"

#include "lol/config/scrub.hpp"
#include "lol/net/sse.hpp"
#include "lol/provider/dialect_util.hpp"
#include "lol/provider/estimate.hpp"
#include "lol/provider/json_util.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <charconv>
#include <format>
#include <functional>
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

// A reply that would not end by itself: a model caught in a loop (GPT: blanks for ever in a call's
// arguments), or one behind a server that does not pass max_tokens on. Nothing of it shows while
// it streams, for minutes, and all of it is billed.
class Runaway {
public:
    explicit Runaway(std::int64_t max_tokens)
        : most_(std::max(max_tokens, kFewestTokens) * 5 / 4) {}

    // One more event. True: what follows it is worth no wait.
    [[nodiscard]] bool after(const StreamEvent& event) {
        const auto* args = std::get_if<ToolCallArgsDelta>(&event);
        std::string_view piece = args != nullptr ? args->json_fragment : std::string_view{};
        if (const auto* text = std::get_if<TextDelta>(&event)) {
            piece = text->text;
        } else if (const auto* thinking = std::get_if<ThinkingDelta>(&event)) {
            piece = thinking->text;
        }
        if (piece.empty()) {
            return false;
        }
        ++pieces_;
        bytes_ += static_cast<std::int64_t>(piece.size());
        const Arguments* call = nullptr;
        if (args != nullptr) {
            auto at = calls_.find(args->id); // a string of its own for each piece is too much
            if (at == calls_.end()) {
                at = calls_.emplace(args->id, Arguments{}).first;
            }
            std::ranges::for_each(piece, [&](char c) { at->second.next(c); });
            call = &at->second;
        }
        // A string of the arguments may be a file's text, blanks or one letter for kilobytes: how
        // much came is the only measure there.
        if (call != nullptr && call->in_string) {
            same_ = 0;
        } else if (piece == last_) {
            ++same_;
        } else {
            last_ = piece;
            same_ = 1;
        }
        return same_ > kSamePieces || (call != nullptr && call->blanks > kBlanks) ||
               tokens() > most_;
    }

    // One more event of the server. True: as many in a row as a whole reply has said nothing lol
    // reads (thinking under a name it does not know).
    [[nodiscard]] bool after_event() {
        silent_ = std::exchange(heard_, pieces_) == pieces_ ? silent_ + 1 : 0;
        return silent_ > most_;
    }

private:
    // Where the arguments of one call are: calls may come side by side, piece by piece.
    struct Arguments {
        bool in_string = false;
        bool escaped = false;   // after a backslash in it
        std::size_t blanks = 0; // in a row, outside of a string

        void next(char c) {
            if (in_string) {
                in_string = escaped || c != '"';
                escaped = !escaped && c == '\\';
            } else {
                in_string = c == '"';
                blanks = c == ' ' || c == '\t' || c == '\r' || c == '\n' ? blanks + 1 : 0;
            }
        }
    };

    // The tokens there are at least: a piece is one or more, unless the server sends letters.
    [[nodiscard]] std::int64_t tokens() const {
        return std::max(std::min(pieces_, bytes_ / 4), bytes_ / 8);
    }

    static constexpr std::int64_t kFewestTokens = 16384; // some limits do not count the thinking
    static constexpr std::int64_t kSamePieces = 2000;
    static constexpr std::size_t kBlanks = 2048;

    std::int64_t most_;
    std::int64_t pieces_ = 0;
    std::int64_t bytes_ = 0;
    std::int64_t same_ = 0;
    std::int64_t silent_ = 0;
    std::int64_t heard_ = 0;                                // pieces_ at the event before
    std::map<std::string, Arguments, std::less<>> calls_{}; // by id
    std::string last_{};
};

// A reply that says nothing while its server holds the line open with comments (`: keep-alive`) and
// pings. Bytes come, so no idle limit ends it, and a run waited for ever on a gateway that had lost
// its upstream.
class Silence {
public:
    explicit Silence(const Request& request)
        : most_(std::max<std::chrono::milliseconds>(
                    detail::kFirstByte, std::chrono::seconds{request.max_tokens / kSlowest}) *
                request.patience) {}

    // At a piece of the body, with how many events were decoded so far. True: it is given up.
    [[nodiscard]] bool too_long(std::int64_t events, SystemTime now) {
        if (events != events_) {
            events_ = events;
            since_ = now;
            pieces_ = 0;
        }
        return ++pieces_ > kFewestPieces && now - since_ > most_;
    }

    [[nodiscard]] std::chrono::milliseconds most() const { return most_; }

private:
    // Tokens a second. A long thought may be all pings: what Claude thinks is not shown unless
    // asked for, and at `max` that has lasted five minutes for 35k tokens. Who gives up too early
    // asks again and is billed again. So a thought may take as long as a slow vendor needs to fill
    // the whole reply with it, and never less than is waited for a first byte. Should one take
    // longer all the same, the router is more patient the next time (Request::patience).
    static constexpr std::int64_t kSlowest = 30;
    // In a silence as long as most_ more pieces than this have come, as net's idle limit is two
    // minutes. Fewer: the clock was set, or it ran on while the machine slept.
    static constexpr int kFewestPieces = 4;

    std::chrono::milliseconds most_;
    std::int64_t events_ = -1; // the first byte counts like an event
    SystemTime since_{};
    int pieces_ = 0; // since then
};

// Puts a character back together that a server cut in two: JavaScript counts an emoji as two
// halves, and a server written in it that cuts a text by length sends one as `\ud83d` at the end of
// an event and the other, `\ude00`, at the start of the next. Neither is JSON that a parser takes,
// and the reply was lost over it. A first half that no second follows says nothing: it is dropped.
// Each is put together within its own field and call: the text may end in half a character where a
// call's arguments begin with half of another, and calls may come side by side, piece by piece.
class Halves {
public:
    // The payload of the next event, with a first half at the end of a field kept back for the next
    // piece of that field. Valid until the next call.
    std::string_view whole(std::string_view data) {
        const bool cut = spell(data);
        if (!cut && kept_.empty()) {
            return data;
        }
        boost::json::parse_options options{};
        options.allow_invalid_utf8 = true; // of spell()
        boost::system::error_code ec{};
        auto event = boost::json::parse(cut ? std::string_view{fixed_} : data, ec, {}, options);
        if (ec) {
            return data; // `[DONE]`, or broken in another way too: the decoder's to say
        }
        std::string field;
        if (const auto* o = event.if_object()) { // what a piece says about whose it is
            for (const auto* key : {"type", "item_id", "index"}) {
                if (const auto* said = o->if_contains(key)) {
                    field += json::serialized(*said);
                }
            }
        }
        join(event, field);
        fixed_ = json::serialized(event);
        return fixed_;
    }

private:
    static constexpr std::size_t kEscape = 6;  // `\ud83d`
    static constexpr std::size_t kSpelled = 3; // the same as spell() writes it
    static constexpr char kLead = '\xED';

    static bool is_first(unsigned half) { return half >= 0xD800 && half < 0xDC00; }

    static bool is_second(unsigned half) { return half >= 0xDC00 && half < 0xE000; }

    // The half that is escaped at `at`; 0: none is.
    static unsigned escaped_at(std::string_view data, std::size_t at) {
        const auto escape = data.substr(std::min(at, data.size()), kEscape);
        unsigned half = 0;
        if (escape.size() == kEscape && escape.starts_with("\\u")) {
            std::from_chars(escape.data() + 2, escape.data() + kEscape, half, 16);
        }
        return is_first(half) || is_second(half) ? half : 0;
    }

    // The same of one that spell() wrote. No character begins with these two bytes.
    static unsigned spelled_at(std::string_view text, std::size_t at) {
        const auto bytes = text.substr(std::min(at, text.size()), kSpelled);
        const auto bits = [&](std::size_t n) {
            return static_cast<unsigned char>(bytes[n]) & 0x3FU;
        };
        return bytes.size() == kSpelled && bytes[0] == kLead && (bits(1) & 0x20U) != 0
                   ? 0xD000U | (bits(1) << 6U) | bits(2)
                   : 0;
    }

    static void add(std::string& out, unsigned lead, unsigned code, unsigned more) {
        out += static_cast<char>(lead);
        for (; more > 0; --more) {
            out += static_cast<char>(0x80U | ((code >> (6 * (more - 1))) & 0x3FU));
        }
    }

    // `data` into fixed_ with each half that stands alone as the three bytes it would have were it
    // a character: a parser takes those when told to. False: there is none.
    bool spell(std::string_view data) {
        std::size_t done = 0; // of `data`, what is in fixed_
        fixed_.clear();
        for (auto at = data.find('\\'); at < data.size(); at = data.find('\\', at)) {
            const auto half = escaped_at(data, at);
            if (half == 0) {
                at += 2; // an escaped backslash is no start of one
            } else if (is_first(half) && is_second(escaped_at(data, at + kEscape))) {
                at += 2 * kEscape;
            } else {
                fixed_ += data.substr(done, at - done);
                add(fixed_, 0xEDU, half, 2);
                at += kEscape;
                done = at;
            }
        }
        if (done > 0) {
            fixed_ += data.substr(done);
        }
        return done > 0;
    }

    // The strings in `v`, each with what was kept of its field. `field`: the way to it, by the
    // index that a call or a choice gives itself, else by its place in the list.
    void join(boost::json::value& v, const std::string& field) {
        if (auto* s = v.if_string()) {
            if (const std::string_view piece{*s}; kept_.contains(field) || piece.contains(kLead)) {
                *s = joined(piece, field);
            }
        } else if (auto* o = v.if_object()) {
            for (auto& member : *o) {
                join(member.value(), std::format("{}/{}", field, std::string_view{member.key()}));
            }
        } else if (auto* a = v.if_array()) {
            for (std::size_t i = 0; i < a->size(); ++i) {
                const auto* item = (*a)[i].if_object();
                const auto index = item != nullptr ? json::int_at(*item, "index") : std::nullopt;
                join((*a)[i],
                     std::format("{}/{}", field, index.value_or(static_cast<std::int64_t>(i))));
            }
        }
    }

    std::string joined(std::string_view piece, const std::string& field) {
        std::string text;
        if (const auto kept = kept_.find(field); kept != kept_.end()) {
            text = std::move(kept->second);
            kept_.erase(kept);
        }
        text += piece;
        std::string out;
        std::size_t done = 0; // of `text`, what is in `out`
        for (auto at = text.find(kLead); at < text.size(); at = text.find(kLead, at)) {
            const auto half = spelled_at(text, at);
            if (half == 0) {
                ++at;
                continue;
            }
            out.append(text, done, at - done);
            const auto next = spelled_at(text, at + kSpelled);
            if (is_first(half) && is_second(next)) {
                const auto code = 0x10000U + ((half - 0xD800U) << 10U) + (next - 0xDC00U);
                add(out, 0xF0U | (code >> 18U), code, 3);
                at += kSpelled;
            } else if (is_second(half)) {
                out += "\xEF\xBF\xBD";
            } else if (at + kSpelled == text.size()) {
                kept_.emplace(field, text.substr(at));
            }
            at += kSpelled;
            done = at;
        }
        return out.append(text, done);
    }

    std::map<std::string, std::string, std::less<>> kept_{}; // the first halves, by field
    std::string fixed_{};
};

// Forwards to the caller and the assembler, and remembers what the router must know: whether
// output started, the first in-stream error, and whether the turn outgrew kMaxTurnBytes or would
// not end (then nothing more is forwarded and reading stops).
class TurnSink final : public EventSink {
public:
    TurnSink(EventSink& caller,
             Assembler& assembler,
             const Endpoint& endpoint,
             std::int64_t max_tokens)
        : caller_(caller), assembler_(assembler), endpoint_(endpoint), runaway_(max_tokens) {}

    void on_event(const StreamEvent& event) override {
        if (over_budget_ || endless_) {
            return;
        }
        ++events_;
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
        if (const auto* e = std::get_if<UsageEvent>(&event);
            e != nullptr && !endpoint_.quirks.billed_cost) {
            // `cost` of a server whose unit is not known: points, cents, its own account's price.
            auto plain = *e;
            plain.usage.cost_usd.reset();
            caller_.on_event(plain);
            assembler_.on_event(plain);
            return;
        }
        if (const auto* e = std::get_if<Stop>(&event);
            e != nullptr && e->reason == StopReason::refusal) {
            refusal_ = Refusal{std::string{e->category}, std::string{e->said}};
        }
        caller_.on_event(event);
        assembler_.on_event(event);
        if (runaway_.after(event)) {
            end();
        }
    }

    // After each event of the server, whatever the decoder made of it.
    void note_event() {
        if (!endless_ && runaway_.after_event()) {
            end();
        }
    }

    [[nodiscard]] bool output_started() const { return output_started_; }

    // What the decoder made of the stream so far, empty deltas included.
    [[nodiscard]] std::int64_t events() const { return events_; }

    [[nodiscard]] std::size_t bytes() const { return bytes_; }

    [[nodiscard]] bool over_budget() const { return over_budget_; }

    [[nodiscard]] bool endless() const { return endless_; }

    [[nodiscard]] const std::optional<std::pair<int, std::string>>& error() const { return error_; }

    // The reply ended as a refusal: the body of the error it stands for, in the shape
    // refuses_content() and describe() read.
    [[nodiscard]] std::optional<std::string> refusal() const {
        if (!refusal_) {
            return std::nullopt;
        }
        const auto& [category, said] = *refusal_;
        boost::json::object error{{"type", "refusal"},
                                  {"message", said.empty() ? "it gave no reason" : said}};
        if (!category.empty()) {
            error["code"] = category;
        }
        return redact(boost::json::serialize(boost::json::object{{"error", std::move(error)}}),
                      endpoint_);
    }

private:
    struct Refusal {
        std::string category{};
        std::string said{};
    };

    // Ended here as max_tokens ends a reply.
    void end() {
        endless_ = true;
        const StreamEvent stop = Stop{StopReason::max_tokens};
        caller_.on_event(stop);
        assembler_.on_event(stop);
    }

    EventSink& caller_;
    Assembler& assembler_;
    const Endpoint& endpoint_;
    bool output_started_ = false;
    bool over_budget_ = false;
    bool endless_ = false;
    Runaway runaway_;
    std::int64_t events_ = 0;
    std::size_t bytes_ = 0;
    std::optional<std::pair<int, std::string>> error_{};
    std::optional<Refusal> refusal_{};
};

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
    auto status = o != nullptr ? detail::base_resp_status(*o) : std::nullopt;
    if (const auto* e = o != nullptr ? o->if_contains("error") : nullptr; e != nullptr) {
        const auto* inner = e->if_object();
        status = inner != nullptr ? detail::status_of_error(*inner) : 400;
    }
    if (status) {
        error.kind = ErrorKind::stream;
        error.status = *status;
        error.message = "error in a 200 reply";
        error.body = redact(std::string{head}, endpoint);
        return;
    }
    const auto line = redact(std::string{head.substr(0, head.find_first_of("\r\n"))}, endpoint);
    error.kind = ErrorKind::broken;
    error.message = std::format("the reply is no event stream ({}): {}",
                                redact(std::string{type}, endpoint),
                                config::first_bytes(line, 200, nullptr));
}

} // namespace

std::string quirks_cache_key(std::string_view host, std::string_view model) {
    return std::format("quirks:v3:{}:{}", host, model);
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

Provider::Learned& Provider::learned_for(std::string_view model, std::string_view stands_for) {
    if (const auto it = learned_.find(model); it != learned_.end()) {
        return it->second;
    }
    const auto host = host_of(endpoint_.base_url);
    // What a week-old 400 taught may no longer hold: the host's defaults come back. So do they
    // when the gateway has moved the alias to another model.
    const auto cached = deps_.cache != nullptr ? deps_.cache->get(quirks_cache_key(host, model))
                                               : std::optional<std::string>{};
    boost::system::error_code ec{};
    const auto json = cached ? boost::json::parse(*cached, ec) : boost::json::value{};
    const auto* o = ec ? nullptr : json.if_object();
    const auto at = o != nullptr ? json::int_at(*o, "at") : std::nullopt;
    const auto before = o != nullptr ? json::string_at(*o, "stands_for") : std::string_view{};
    const bool holds = at && now() - SystemTime{std::chrono::seconds{*at}} < kLearnedLife &&
                       (stands_for.empty() || stands_for == before);

    Learned learned{.stands_for = std::string{holds ? before : stands_for}};
    learned.quirks = quirks_for_model(
        endpoint_.quirks, host, learned.stands_for.empty() ? model : learned.stands_for);
    if (holds) {
        if (const auto* quirks = o->if_contains("quirks")) {
            learned.quirks = quirks_from_json(*quirks, learned.quirks).value_or(learned.quirks);
        }
        if (const auto form = json::string_at(*o, "thinking");
            form == kAdaptive || form == kBudget) {
            learned.thinking = form == kAdaptive ? ThinkingForm::adaptive : ThinkingForm::budget;
        }
    }
    return learned_.emplace(std::string{model}, learned).first->second;
}

Endpoint Provider::endpoint_for(std::string_view model, std::string_view stands_for) {
    const std::scoped_lock lock(mutex_);
    Endpoint endpoint = endpoint_;
    const auto& learned = learned_for(model, stands_for);
    endpoint.stands_for = learned.stands_for;
    endpoint.quirks = learned.quirks;
    endpoint.thinking = learned.thinking;
    return endpoint;
}

Quirks Provider::quirks_for(std::string_view model, std::string_view stands_for) {
    return endpoint_for(model, stands_for).quirks;
}

bool Provider::says_over_high(std::string_view model, std::string_view stands_for) {
    const auto quirks = quirks_for(model, stands_for);
    return quirks.over_high &&
           (dialect_ == Dialect::anthropic ||
            (quirks.efforts != Efforts::none && quirks.thinking != ThinkingFormat::none &&
             quirks.thinking != ThinkingFormat::qwen));
}

void Provider::note_served(const Request& request, std::span<const net::Header> headers) {
    const auto served = net::find_header(headers, "x-router-served-model");
    if (!served || !request.stands_for.empty() || says_vendor(request.model)) {
        return; // the name or the list says it
    }
    const std::scoped_lock lock(mutex_);
    auto& learned = learned_for(request.model, {});
    if (learned.stands_for == *served || (learned.stands_for.empty() && !says_vendor(*served))) {
        return; // known, or nobody says it
    }
    if (!learned.stands_for.empty()) { // the alias was moved: what the old model taught goes
        learned = Learned{.quirks = endpoint_.quirks};
    }
    learned.stands_for = *served;
    learned.quirks = quirks_for_model(learned.quirks, host_of(endpoint_.base_url), *served);
    remember(request.model, learned);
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
    if (!learned.stands_for.empty()) {
        o["stands_for"] = learned.stands_for;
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
    auto& learned = learned_for(request.model, request.stands_for);
    if (dialect_ == Dialect::anthropic) {
        if (auto wanted = thinking_form_from_400(body, thinking_form(tried, request))) {
            learned.thinking = wanted;
        } else if (learned.quirks.cache_ttl && body.contains("ttl") && sent.contains("\"ttl\"")) {
            learned.quirks.cache_ttl = false; // a host that takes only five-minute marks
        } else if (learned.quirks.over_high && refuses_level(body, sent)) {
            learned.quirks.over_high = false;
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
    // Learning is the only re-send: a 400 that names a parameter flips its flag, or (in the
    // Anthropic format) names the other thinking form. In the OpenAI formats twice, as one vendor
    // can ask for two things in turn (its reasoning back, then on every turn); the thinking form
    // flips once, or two that refuse each other's would be asked in turn.
    const int attempts = dialect_ == Dialect::anthropic ? 2 : 3;
    for (int attempt = 1;; ++attempt) {
        const Endpoint endpoint = endpoint_for(request.model, request.stands_for);
        Error base{.provider = name_, .model = request.model};
        if (auto safe = check_endpoint(endpoint); !safe) {
            co_return std::unexpected(std::move(safe.error()));
        }

        std::pmr::monotonic_buffer_resource arena(kTurnArenaBytes);
        net::SseParser parser(&arena);
        auto decoder = make_decoder(dialect_);
        Assembler assembler{};
        TurnSink turn(sink, assembler, endpoint, request.max_tokens);
        Halves halves{};
        Silence silence(request);
        bool silent = false;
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
                decoder->on_event((*next)->event, halves.whole((*next)->data), turn);
                if (turn.error() || turn.over_budget() || decoder->done()) {
                    // An error event or a runaway turn ends it; after the dialect's last event
                    // nothing more is decoded, so what follows cannot cost a whole reply.
                    return false;
                }
                turn.note_event();
                if (turn.endless()) {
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
                if (drain([&] { return parser.next(); })) {
                    silent = silence.too_long(turn.events(), now());
                    return silent ? net::Next::stop : net::Next::more;
                }
                // Only a reply that ended by itself leaves a connection worth keeping: any other
                // is closed, or the server would go on writing (and billing) it.
                return decoder->done() && !turn.error() && !turn.over_budget() && !turn.endless()
                           ? net::Next::done
                           : net::Next::stop;
            });
        if (turn.endless()) {
            Message message = assembler.take();
            message.model = request.model;
            message.provider = name_;
            // Its last count never came: the router estimates the output, and the cost.
            message.usage.out = 0;
            message.usage.cost_usd.reset();
            co_return message;
        }
        // The stop is the reply's end; what may follow it is its usage and a last event.
        const bool whole = assembler.stopped() && !turn.error();

        const auto note_output = [&](bool billed) {
            base.output_started = turn.output_started();
            base.usage = assembler.usage();
            if (!assembler.stopped()) {
                base.usage.cost_usd.reset(); // said before the reply ended, it is no bill
            }
            if (base.output_started || billed) {
                const auto counted = estimate_usage(request, turn.bytes(), base.usage);
                base.likely = counted.likely;
                base.at_most = counted.most;
            }
        };
        // A refusal is no answer and no turn of the conversation: what came of it is void, and the
        // vendors bill it all the same.
        const auto finished = [&]() -> std::expected<Message, Error> {
            if (auto refusal = turn.refusal()) {
                note_output(true);
                base.kind = ErrorKind::stream;
                base.status = 403; // the status OpenRouter gives it, whoever refuses
                base.body = std::move(*refusal);
                return std::unexpected(std::move(base));
            }
            Message message = assembler.take();
            message.model = request.model;
            message.provider = name_;
            return message;
        };
        if (silent && !whole) {
            // A connection that is as good as lost, though no quick try is worth it: the router
            // goes by Error::silent. Billed: it may have thought all the while.
            base.kind = ErrorKind::transport;
            base.silent = silence.most();
            base.message =
                std::format("nothing but keep-alives for {} min",
                            std::chrono::duration_cast<std::chrono::minutes>(base.silent).count());
            note_output(true);
            co_return std::unexpected(std::move(base));
        }
        if (!response && !whole) {
            auto lost = from_net(response.error(), name_);
            base.kind = lost.kind;
            base.message = std::move(lost.message);
            base.fix = std::move(lost.fix);
            // An Esc or a timeout stops the wait, not the bill: the server had the request and may
            // have thought all the while. A reset before any byte took nothing: not counted, or
            // the retries of an outage would spend the cap.
            const auto code = response.error().code;
            note_output(response.error().sent &&
                        (code == net::Code::cancelled || code == net::Code::timeout));
            co_return std::unexpected(std::move(base));
        }
        if (!response) { // failed after the reply was whole: it is kept, not paid for again
            co_return finished();
        }
        note_served(request, response->headers);
        if (deps_.gauge != nullptr && deps_.clock != nullptr) {
            if (auto reading =
                    reading_from_rate_limit_headers(response->headers, deps_.clock->now())) {
                // A reading, no verdict: behind a gateway the next call goes to another account,
                // and anywhere else a 429 says when to come back.
                reading->exhausted = false;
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
                if (base.status == 400 && attempt < attempts &&
                    learn(response->body, sent, endpoint, request) &&
                    (request.max_tokens != request.longest_reply ||
                     says_over_high(request.model, request.stands_for))) {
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
            note_output(true);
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
                if (const auto data = halves.whole(event->data); whole_payload(data)) {
                    decoder->on_event(event->event, data, turn);
                }
            }
            decoder->finish(turn);
        }
        note_output(false);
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
        co_return finished();
    }
}

} // namespace lol::provider
