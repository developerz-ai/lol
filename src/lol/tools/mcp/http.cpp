#include "lol/tools/mcp/http.hpp"

#include "lol/net/sse.hpp"
#include "lol/tools/mcp/client.hpp"
#include "lol/tools/web/http.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/error.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <deque>
#include <format>
#include <functional>
#include <iterator>
#include <memory>
#include <memory_resource>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace lol::tools::mcp {

namespace asio = boost::asio;
namespace json = boost::json;
using namespace boost::asio::experimental::awaitable_operators;
using std::chrono::duration_cast;
using std::chrono::milliseconds;

namespace {

// A configured value shorter than this is not treated as a secret (it would redact common words).
constexpr std::size_t kMinSecret = 4;
constexpr std::string_view kRedacted = "[redacted]";
// How long a message that nobody waits for may take: the notifications/cancelled for an abandoned
// request, the reply to a ping.
constexpr auto kNotice = milliseconds(2'000);
constexpr std::int64_t kInvalidParams = -32602;

bool iequals(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) ==
               std::tolower(static_cast<unsigned char>(y));
    });
}

// The server as diagnostics name it: its configured name and the URL's origin
// (scheme://host[:port]). Never the path, query, fragment or userinfo: a token may sit in any of
// them (`https://host/mcp/<token>/sse`, `?key=`, `user:pw@`).
std::string endpoint_label(const ServerConfig& c) {
    const std::string_view url = c.url;
    const auto scheme = url.find("://");
    const auto host_at = scheme == std::string_view::npos ? 0 : scheme + 3;
    const auto end = url.find_first_of("/?#", host_at);
    auto authority = url.substr(host_at, end == std::string_view::npos ? url.npos : end - host_at);
    if (const auto at = authority.rfind('@'); at != std::string_view::npos) {
        authority.remove_prefix(at + 1);
    }
    return std::format("{} ({}{})", c.name, url.substr(0, host_at), authority);
}

// Every configured value that may carry a credential: header values (and the token after a
// scheme word like "Bearer"), env values, and the URL's userinfo and query values.
std::vector<std::string> secrets_of(const ServerConfig& c) {
    std::vector<std::string> out;
    const auto keep = [&out](std::string_view v) {
        if (v.size() >= kMinSecret) {
            out.emplace_back(v);
        }
    };
    for (const auto& [k, v] : c.headers) {
        keep(v);
        if (const auto sp = v.rfind(' '); sp != std::string::npos) {
            keep(std::string_view(v).substr(sp + 1));
        }
    }
    for (const auto& [k, v] : c.env) {
        keep(v);
    }
    const std::string_view url = c.url;
    if (const auto scheme = url.find("://"); scheme != std::string_view::npos) {
        const auto host_at = scheme + 3;
        const auto end = url.find_first_of("/?#", host_at);
        const auto authority =
            url.substr(host_at, end == std::string_view::npos ? url.npos : end - host_at);
        if (const auto at = authority.rfind('@'); at != std::string_view::npos) {
            const auto info = authority.substr(0, at);
            keep(info);
            if (const auto colon = info.find(':'); colon != std::string_view::npos) {
                keep(info.substr(colon + 1));
            }
        }
    }
    // The URL itself and its path: a transport error may quote the URL, and a token may be a path
    // segment.
    keep(url);
    if (const auto scheme = url.find("://"); scheme != std::string_view::npos) {
        if (const auto path = url.find('/', scheme + 3); path != std::string_view::npos) {
            keep(url.substr(path));
        }
    }
    if (const auto q = url.find('?'); q != std::string_view::npos) {
        auto query = url.substr(
            q + 1,
            url.find('#', q) == std::string_view::npos ? url.npos : url.find('#', q) - q - 1);
        while (!query.empty()) {
            const auto amp = query.find('&');
            const auto pair = query.substr(0, amp);
            if (const auto eq = pair.find('='); eq != std::string_view::npos) {
                keep(pair.substr(eq + 1));
            }
            query = amp == std::string_view::npos ? std::string_view{} : query.substr(amp + 1);
        }
    }
    // Longest first, so a token inside a longer header value is covered by the longer match.
    std::ranges::sort(out, [](const auto& a, const auto& b) { return a.size() > b.size(); });
    return out;
}

// Local lookup so this file depends on the web seam's interface only, not its implementation.
std::string header_of(const web::HttpResponse& r, std::string_view name) {
    for (const auto& [k, v] : r.headers) {
        if (iequals(k, name)) {
            return v;
        }
    }
    return {};
}

// A message, or each of a batch of them, which protocol 2025-03-26 allows.
void add_messages(json::value v, std::vector<json::value>& to) {
    if (auto* batch = v.if_array(); batch != nullptr) {
        std::ranges::move(*batch, std::back_inserter(to));
    } else {
        to.push_back(std::move(v));
    }
}

// What a server asks in the stream of a call, and waits for before it goes on.
struct Asked {
    explicit Asked(const asio::any_io_executor& ex) : news(ex, Clock::time_point::max()) {}

    std::deque<std::string> replies; // to send
    asio::steady_timer news;         // cancelled with each
    std::string strange{};           // strange_answer() of the stream
};

// True of a body once one of its events answers request `id`: some servers hold the stream open
// after it, and the call waited out its time. Each piece is read once; JSON has no event.
std::function<bool(std::string_view)> answer_to(std::int64_t id, std::shared_ptr<Asked> asked) {
    return [id, asked = std::move(asked), seen = 0UZ, events = std::make_shared<net::SseParser>()](
               std::string_view body) mutable {
        events->feed(body.substr(std::exchange(seen, body.size())));
        for (auto event = events->next(); event && *event; event = events->next()) {
            std::vector<json::value> messages;
            if (auto v = parse_json((*event)->data)) {
                add_messages(std::move(*v), messages);
            } else if (id_of_deep((*event)->data) == id) {
                return true;
            }
            for (const auto& m : messages) {
                const auto in = classify(m);
                if (!in || in->kind == Incoming::Kind::notification) {
                    continue;
                }
                if (in->kind == Incoming::Kind::request) {
                    asked->replies.push_back(json::serialize(reply_to(*in)));
                    asked->news.cancel();
                } else if (id_of(in->id) == id) {
                    return true;
                } else {
                    asked->strange = strange_answer(in->id, id);
                }
            }
        }
        return false;
    };
}

class HttpTransport final : public Transport {
public:
    HttpTransport(web::Http& http, ServerConfig config)
        : http_(http)
        , config_(std::move(config))
        , label_(endpoint_label(config_))
        , secrets_(secrets_of(config_)) {}

    boost::asio::awaitable<std::expected<json::value, RpcError>>
    request(std::string method, json::value params, Clock::time_point deadline) override {
        const auto id = next_id_++;
        if (Clock::now() >= deadline) {
            co_return std::unexpected(RpcError{.kind = RpcError::Kind::timeout, .message = method});
        }
        std::optional<std::expected<web::HttpResponse, RpcError>> sent;
        bool cancelled = false;
        const auto asked = std::make_shared<Asked>(co_await asio::this_coro::executor);
        auto message = json::serialize(make_request(id, method, std::move(params)));
        try {
            auto raced = co_await (post(std::move(message), deadline, answer_to(id, asked)) ||
                                   send_replies(asked));
            if (raced.index() == 0) {
                sent = std::get<0>(std::move(raced));
            } else { // the replies end first when the caller cancels, and only then
                cancelled = true;
            }
        } catch (const boost::system::system_error& e) {
            if (e.code() != asio::error::operation_aborted) {
                throw;
            }
            cancelled = true;
        }
        if (cancelled || (!*sent && sent->error().kind == RpcError::Kind::timeout)) {
            // The POST may have reached the server: tell it to stop, once, bounded. Never a replay.
            co_await asio::this_coro::reset_cancellation_state();
            (void)co_await notify(
                "notifications/cancelled",
                json::object{{"requestId", id}, {"reason", cancelled ? "cancelled" : "timeout"}},
                Clock::now() + kNotice);
            co_return std::unexpected(
                RpcError{.kind = cancelled ? RpcError::Kind::cancelled : RpcError::Kind::timeout,
                         .message = std::format("{} got no answer{}", method, asked->strange)});
        }
        auto& resp = *sent;
        if (!resp) {
            co_return std::unexpected(resp.error());
        }
        if (const auto sid = header_of(*resp, "mcp-session-id"); !sid.empty()) {
            session_ = sid;
        }
        // Responses may come as a JSON object, a batch array, or SSE events; notifications ride
        // along.
        std::vector<json::value> messages;
        bool too_deep = false;
        if (iequals(header_of(*resp, "content-type").substr(0, 17), "text/event-stream")) {
            for (const auto& data : sse_data(resp->body)) {
                if (auto v = parse_json(data)) {
                    add_messages(std::move(*v), messages);
                } else {
                    too_deep = too_deep || v.error() == json::error::too_deep;
                }
            }
        } else {
            auto v = parse_json(resp->body);
            if (!v) {
                co_return std::unexpected(RpcError{
                    .kind = RpcError::Kind::transport,
                    .message =
                        v.error() == json::error::too_deep
                            ? std::format("{}: {}", label_, kTooDeep)
                            : std::format("{}: not JSON ({} bytes)", label_, resp->body.size())});
            }
            add_messages(std::move(*v), messages);
        }
        std::optional<std::expected<json::value, RpcError>> answer;
        for (const auto& m : messages) {
            auto in = classify(m);
            if (!in) {
                continue;
            }
            if (in->kind == Incoming::Kind::notification && on_notification_) {
                on_notification_(in->method, in->params);
            } else if (in->kind == Incoming::Kind::response && id_of(in->id) != id) {
                asked->strange = strange_answer(in->id, id);
            } else if (in->kind == Incoming::Kind::response) {
                if (in->error) {
                    // The server's own text is never forwarded: it may echo a credential that no
                    // redaction can recognise (a short token, a derived value). Code and method.
                    auto error = *in->error;
                    error.message = error.code == kInvalidParams
                                        ? method + ": the server refused the arguments, compare "
                                                   "them with the tool's schema"
                                        : method;
                    answer = std::unexpected(std::move(error));
                } else {
                    answer = std::move(in->result);
                }
            }
        }
        if (!answer && too_deep) {
            co_return std::unexpected(RpcError{.kind = RpcError::Kind::transport,
                                               .message = std::format("{}: {}", label_, kTooDeep)});
        }
        if (!answer) {
            co_return std::unexpected(RpcError{
                .kind = RpcError::Kind::transport,
                .message = std::format("{}: no response for {} in {} message(s), {} bytes{}",
                                       label_,
                                       method,
                                       messages.size(),
                                       resp->body.size(),
                                       asked->strange)});
        }
        co_return std::move(*answer);
    }

    boost::asio::awaitable<std::expected<void, RpcError>>
    notify(std::string method, json::value params, Clock::time_point deadline) override {
        if (Clock::now() >= deadline) {
            co_return std::unexpected(RpcError{.kind = RpcError::Kind::timeout, .message = method});
        }
        auto resp =
            co_await post(json::serialize(make_notification(method, std::move(params))), deadline);
        if (!resp) {
            co_return std::unexpected(resp.error());
        }
        co_return std::expected<void, RpcError>{};
    }

    void on_notification(NotificationFn fn) override { on_notification_ = std::move(fn); }

    boost::asio::awaitable<void> close(Clock::time_point by) override {
        if (closing_ && by < closing_->expiry()) {
            closing_->expires_at(by); // closing already: over sooner
        }
        if (closed_ || session_.empty()) {
            closed_ = true;
            co_return;
        }
        closed_ = true;
        web::HttpRequest req;
        req.method = "DELETE";
        req.url = config_.url;
        req.headers = base_headers();
        const auto limit = std::make_shared<asio::steady_timer>(
            co_await asio::this_coro::executor, std::min(by, Clock::now() + milliseconds(5'000)));
        closing_ = limit;
        // Best effort: the server expires the session itself if this does not arrive.
        (void)co_await (http_.request(std::move(req)) || expired(limit));
        closing_.reset();
        session_.clear();
    }

    void ask_to_stop() noexcept override { closed_ = true; }

    void kill_now(Clock::time_point /*by*/) noexcept override { closed_ = true; }

    // An expired session is dead for calls: the manager opens a new one on the next call.
    [[nodiscard]] bool alive() const override {
        return !closed_ && !expired_ && last_error_.empty();
    }

    [[nodiscard]] std::string diagnostics() const override {
        return last_error_.empty() ? std::string("connection closed") : last_error_;
    }

    void reset_session() override {
        session_.clear();
        last_error_.clear();
        expired_ = false;
    }

    void use_protocol(std::string version) override { protocol_ = std::move(version); }

    [[nodiscard]] bool speaks_first_protocol() const override { return false; }

    [[nodiscard]] bool hears_changes() const override { return false; }

private:
    // Sends what `asked` collects, until the call it is raced with is over. How the server takes a
    // reply is no news of the connection: the call itself says how that is.
    asio::awaitable<void> send_replies(std::shared_ptr<Asked> asked) {
        while ((co_await asio::this_coro::cancellation_state).cancelled() ==
               asio::cancellation_type::none) {
            if (asked->replies.empty()) {
                (void)co_await asked->news.async_wait(asio::as_tuple(asio::use_awaitable));
                continue;
            }
            web::HttpRequest req{.method = "POST",
                                 .url = config_.url,
                                 .headers = base_headers(),
                                 .body = std::move(asked->replies.front())};
            asked->replies.pop_front();
            req.idle_timeout = kNotice;
            (void)co_await http_.request(std::move(req));
        }
    }

    static asio::awaitable<void> expired(std::shared_ptr<asio::steady_timer> limit) {
        while (Clock::now() < limit->expiry()) { // moving it ends a wait
            (void)co_await limit->async_wait(asio::as_tuple(asio::use_awaitable));
        }
    }

    // Diagnostics never carry a response body; text that may (an underlying HTTP error, a
    // server's error message) has every configured credential replaced.
    [[nodiscard]] std::string redact(std::string text) const {
        for (const auto& secret : secrets_) {
            for (auto at = text.find(secret); at != std::string::npos;
                 at = text.find(secret, at + kRedacted.size())) {
                text.replace(at, secret.size(), kRedacted);
            }
        }
        return text;
    }

    [[nodiscard]] web::Headers base_headers() const {
        web::Headers h{{"Content-Type", "application/json"},
                       {"Accept", "application/json, text/event-stream"},
                       {"MCP-Protocol-Version", protocol_}};
        if (!session_.empty()) {
            h.emplace_back("Mcp-Session-Id", session_);
        }
        h.insert(h.end(), config_.headers.begin(), config_.headers.end());
        return h;
    }

    // One POST, bounded by the absolute deadline (a server that trickles bytes cannot hold it past
    // the deadline: the idle timeout alone would let it).
    boost::asio::awaitable<std::expected<web::HttpResponse, RpcError>>
    post(std::string body,
         Clock::time_point deadline,
         std::function<bool(std::string_view)> enough = {}) {
        web::HttpRequest req{.method = "POST",
                             .url = config_.url,
                             .headers = base_headers(),
                             .body = std::move(body)};
        req.idle_timeout =
            std::max(milliseconds(1), duration_cast<milliseconds>(deadline - Clock::now()));
        req.enough = std::move(enough);
        const bool had_session = !session_.empty();
        asio::steady_timer timer(co_await asio::this_coro::executor, deadline);
        auto raced = co_await (http_.request(std::move(req)) ||
                               timer.async_wait(asio::as_tuple(asio::use_awaitable)));
        if (raced.index() == 1) {
            // The timer also ends when the caller cancels: that is a cancellation, not a timeout.
            if (std::get<0>(std::get<1>(raced)) == asio::error::operation_aborted) {
                throw boost::system::system_error(asio::error::operation_aborted);
            }
            co_return std::unexpected(
                RpcError{.kind = RpcError::Kind::timeout,
                         .message = std::format("{}: no answer before the deadline", label_)});
        }
        auto resp = std::get<0>(std::move(raced));
        // The client answers a cancelled request with an error: no failure of the server's.
        if (!resp && (co_await asio::this_coro::cancellation_state).cancelled() !=
                         asio::cancellation_type::none) {
            throw boost::system::system_error(asio::error::operation_aborted);
        }
        if (!resp) {
            last_error_ = std::format("{}: {}", label_, redact(resp.error()));
            co_return std::unexpected(
                RpcError{.kind = RpcError::Kind::transport, .message = last_error_});
        }
        if (resp->status == 404 && had_session) {
            expired_ = true;
            co_return std::unexpected(
                RpcError{.kind = RpcError::Kind::session_expired, .message = label_});
        }
        if (resp->status >= 400) {
            // Another agent may have logged in to it with OAuth, which lol does not do.
            auto why =
                resp->status == 401
                    ? std::format("{}: HTTP 401: it wants a login (fix: give it a token, headers: "
                                  "{{\"Authorization\": \"Bearer ${{TOKEN}}\"}} in .mcp.json)",
                                  label_)
                    : std::format("{}: HTTP {} ({} bytes of body, not shown)",
                                  label_,
                                  resp->status,
                                  resp->body.size());
            // Too many requests, or a gateway whose server is busy: the session, and what the
            // server holds for it, is still there.
            constexpr std::array kBusy{429, 502, 503, 504};
            if (!std::ranges::contains(kBusy, resp->status)) {
                last_error_ = why;
            }
            co_return std::unexpected(
                RpcError{.kind = RpcError::Kind::transport, .message = std::move(why)});
        }
        co_return std::move(*resp);
    }

    web::Http& http_;
    ServerConfig config_;
    std::string label_;
    std::vector<std::string> secrets_;
    std::string protocol_{kProtocol};
    std::string session_;
    std::shared_ptr<asio::steady_timer> closing_; // while the DELETE is waited for
    bool expired_ = false;
    std::int64_t next_id_ = 1;
    bool closed_ = false;
    std::string last_error_;
    NotificationFn on_notification_;
};

} // namespace

std::vector<std::string> sse_data(std::string_view body) {
    // No event is larger than the body, so none is refused for its size.
    net::SseParser parser(std::pmr::get_default_resource(), body.size() + 1);
    std::vector<std::string> out;
    parser.feed(body);
    for (auto event = parser.next(); event && *event; event = parser.next()) {
        out.emplace_back((*event)->data);
    }
    if (const auto last = parser.finish(); last && *last) { // without its closing blank line
        out.emplace_back((*last)->data);
    }
    return out;
}

std::shared_ptr<Transport> start_http(web::Http& http, const ServerConfig& config) {
    return std::make_shared<HttpTransport>(http, config);
}

} // namespace lol::tools::mcp
