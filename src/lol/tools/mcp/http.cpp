#include "lol/tools/mcp/http.hpp"

#include "lol/tools/mcp/client.hpp"
#include "lol/tools/web/http.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <cctype>
#include <format>
#include <optional>
#include <utility>
#include <variant>

namespace lol::tools::mcp {

namespace asio = boost::asio;
namespace json = boost::json;
using namespace boost::asio::experimental::awaitable_operators;
using std::chrono::duration_cast;
using std::chrono::milliseconds;

namespace {

constexpr std::size_t kExcerpt = 300;
// How long the notifications/cancelled for an abandoned request may take.
constexpr auto kCancelNotice = milliseconds(2'000);

bool iequals(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) ==
               std::tolower(static_cast<unsigned char>(y));
    });
}

// scheme://host[:port]/path of a URL: no userinfo, query or fragment, where an expanded ${TOKEN}
// may sit. Every diagnostic names the endpoint by this, never by the configured URL.
std::string endpoint_label(std::string_view url) {
    auto cut = url.find_first_of("?#");
    std::string_view base = url.substr(0, cut);
    const auto scheme = base.find("://");
    const auto host_at = scheme == std::string_view::npos ? 0 : scheme + 3;
    const auto path_at = base.find('/', host_at);
    const auto authority =
        base.substr(host_at, path_at == std::string_view::npos ? base.npos : path_at - host_at);
    std::string out(base.substr(0, host_at));
    if (const auto at = authority.rfind('@'); at != std::string_view::npos) {
        out.append(authority.substr(at + 1));
    } else {
        out.append(authority);
    }
    if (path_at != std::string_view::npos) {
        out.append(base.substr(path_at));
    }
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

class HttpTransport final : public Transport {
public:
    HttpTransport(web::Http& http, ServerConfig config)
        : http_(http), config_(std::move(config)), label_(endpoint_label(config_.url)) {}

    boost::asio::awaitable<std::expected<json::value, RpcError>>
    request(std::string method, json::value params, Clock::time_point deadline) override {
        const auto id = next_id_++;
        if (Clock::now() >= deadline) {
            co_return std::unexpected(RpcError{.kind = RpcError::Kind::timeout, .message = method});
        }
        std::optional<std::expected<web::HttpResponse, RpcError>> sent;
        bool cancelled = false;
        try {
            sent = co_await post(json::serialize(make_request(id, method, std::move(params))),
                                 deadline);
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
                Clock::now() + kCancelNotice);
            co_return std::unexpected(
                RpcError{.kind = cancelled ? RpcError::Kind::cancelled : RpcError::Kind::timeout,
                         .message = std::format("{} got no answer", method)});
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
        if (iequals(header_of(*resp, "content-type").substr(0, 17), "text/event-stream")) {
            for (const auto& data : sse_data(resp->body)) {
                boost::system::error_code ec;
                auto v = json::parse(data, ec);
                if (!ec) {
                    messages.push_back(std::move(v));
                }
            }
        } else {
            boost::system::error_code ec;
            auto v = json::parse(resp->body, ec);
            if (ec) {
                co_return std::unexpected(RpcError{
                    .kind = RpcError::Kind::transport,
                    .message = std::format("{}: not JSON: {}", label_, excerpt(resp->body))});
            }
            if (v.is_array()) {
                for (auto& m : v.get_array()) {
                    messages.push_back(std::move(m));
                }
            } else {
                messages.push_back(std::move(v));
            }
        }
        std::optional<std::expected<json::value, RpcError>> answer;
        for (const auto& m : messages) {
            auto in = classify(m);
            if (!in) {
                continue;
            }
            if (in->kind == Incoming::Kind::notification && on_notification_) {
                on_notification_(in->method, in->params);
            } else if (in->kind == Incoming::Kind::response && id_of(in->id) == id) {
                if (in->error) {
                    answer = std::unexpected(*in->error);
                } else {
                    answer = std::move(in->result);
                }
            }
        }
        if (!answer) {
            co_return std::unexpected(
                RpcError{.kind = RpcError::Kind::transport,
                         .message = std::format(
                             "{}: no response for {} in {}", label_, method, excerpt(resp->body))});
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

    boost::asio::awaitable<void> close() override {
        if (closed_ || session_.empty()) {
            closed_ = true;
            co_return;
        }
        closed_ = true;
        web::HttpRequest req;
        req.method = "DELETE";
        req.url = config_.url;
        req.headers = base_headers();
        req.idle_timeout = milliseconds(5'000);
        // Best effort: the server expires the session itself if this does not arrive.
        (void)co_await http_.request(std::move(req));
        session_.clear();
    }

    void kill_now() noexcept override { closed_ = true; }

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

private:
    static std::string excerpt(std::string_view body) {
        return std::string(body.substr(0, kExcerpt));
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
    post(std::string body, Clock::time_point deadline) {
        web::HttpRequest req{.method = "POST",
                             .url = config_.url,
                             .headers = base_headers(),
                             .body = std::move(body)};
        req.idle_timeout =
            std::max(milliseconds(1), duration_cast<milliseconds>(deadline - Clock::now()));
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
        if (!resp) {
            last_error_ = std::format("{}: {}", label_, resp.error());
            co_return std::unexpected(
                RpcError{.kind = RpcError::Kind::transport, .message = last_error_});
        }
        if (resp->status == 404 && had_session) {
            expired_ = true;
            co_return std::unexpected(
                RpcError{.kind = RpcError::Kind::session_expired, .message = label_});
        }
        if (resp->status >= 400) {
            last_error_ = std::format("{}: HTTP {}: {}", label_, resp->status, excerpt(resp->body));
            co_return std::unexpected(
                RpcError{.kind = RpcError::Kind::transport, .message = last_error_});
        }
        co_return std::move(*resp);
    }

    web::Http& http_;
    ServerConfig config_;
    std::string label_;
    std::string protocol_{kProtocol};
    std::string session_;
    bool expired_ = false;
    std::int64_t next_id_ = 1;
    bool closed_ = false;
    std::string last_error_;
    NotificationFn on_notification_;
};

} // namespace

std::vector<std::string> sse_data(std::string_view body) {
    std::vector<std::string> out;
    std::string data;
    bool has_data = false;
    auto flush = [&] {
        if (has_data) {
            out.push_back(std::move(data));
        }
        data.clear();
        has_data = false;
    };
    while (!body.empty()) {
        const auto nl = body.find('\n');
        auto line = body.substr(0, nl);
        body = nl == std::string_view::npos ? std::string_view{} : body.substr(nl + 1);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (line.empty()) {
            flush();
            continue;
        }
        if (line.starts_with("data:")) {
            auto v = line.substr(5);
            if (!v.empty() && v.front() == ' ') {
                v.remove_prefix(1);
            }
            if (has_data) {
                data.push_back('\n');
            }
            data.append(v);
            has_data = true;
        }
    }
    flush();
    return out;
}

std::shared_ptr<Transport> start_http(web::Http& http, const ServerConfig& config) {
    return std::make_shared<HttpTransport>(http, config);
}

} // namespace lol::tools::mcp
