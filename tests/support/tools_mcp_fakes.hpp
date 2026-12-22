#pragma once

// Test doubles for the MCP client: an in-memory CatalogCache, a scripted web::Http, and the
// python3 fake stdio server (tests/fixtures/mcp/fake_server.py).

#include "lol/tools/mcp/config.hpp"
#include "lol/tools/mcp/manager.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/web/http.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <chrono>
#include <csignal>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace lol::test {

inline std::filesystem::path mcp_fixture(std::string_view name) {
    return std::filesystem::path(__FILE__).parent_path().parent_path() / "fixtures" / "mcp" / name;
}

// Empty when python3 is not installed (the stdio tests SKIP then).
inline std::filesystem::path python3() {
    return tools::find_program("python3");
}

// lol ignores SIGPIPE process-wide at startup (16 § Sockets); the tests that write to a server
// they killed need the same, or the write kills the test binary.
inline void ignore_sigpipe() {
    (void)std::signal(SIGPIPE, SIG_IGN);
}

inline tools::mcp::ServerConfig fake_stdio(std::string name, tools::mcp::KeyValues env = {}) {
    ignore_sigpipe();
    tools::mcp::ServerConfig c;
    c.name = std::move(name);
    c.kind = tools::mcp::Kind::stdio;
    c.command = python3().string();
    c.args = {mcp_fixture("fake_server.py").string()};
    c.env = std::move(env);
    return c;
}

class FakeCache final : public tools::mcp::CatalogCache {
public:
    std::optional<std::string> get(std::string_view hash) override {
        ++gets;
        const auto it = entries.find(std::string(hash));
        if (it == entries.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    void put(std::string_view hash, std::string_view tools_json) override {
        entries[std::string(hash)] = std::string(tools_json);
    }

    std::map<std::string, std::string> entries;
    int gets = 0;
};

// Answers each request with the next scripted reply; records every request.
class FakeHttp final : public tools::web::Http {
public:
    using Reply = std::function<std::expected<tools::web::HttpResponse, std::string>(
        const tools::web::HttpRequest&)>;

    boost::asio::awaitable<std::expected<tools::web::HttpResponse, std::string>>
    request(tools::web::HttpRequest req) override {
        requests.push_back(req);
        if (replies.empty()) {
            co_return std::unexpected(std::string("fake http: no scripted reply"));
        }
        auto reply = std::move(replies.front());
        replies.pop_front();
        if (const auto wait = std::exchange(delay, {}); wait.count() > 0) {
            boost::asio::steady_timer t(co_await boost::asio::this_coro::executor, wait);
            const auto [ec] =
                co_await t.async_wait(boost::asio::as_tuple(boost::asio::use_awaitable));
            if (ec) {
                co_return std::unexpected("request cancelled"); // as net's client: no throw
            }
        }
        co_return reply(requests.back());
    }

    // A reply that answers a JSON-RPC request with `result` for the id it was sent.
    static Reply
    json_result(boost::json::value result, tools::web::Headers headers = {}, bool sse = false) {
        return [result = std::move(result), headers = std::move(headers), sse](
                   const tools::web::HttpRequest& req)
                   -> std::expected<tools::web::HttpResponse, std::string> {
            const auto sent = boost::json::parse(req.body);
            const boost::json::object msg{
                {"jsonrpc", "2.0"}, {"id", sent.at("id")}, {"result", result}};
            tools::web::HttpResponse r;
            r.status = 200;
            r.headers = headers;
            if (sse) {
                r.headers.emplace_back("Content-Type", "text/event-stream");
                r.body = "event: message\ndata: " + boost::json::serialize(msg) + "\n\n";
            } else {
                r.headers.emplace_back("Content-Type", "application/json");
                r.body = boost::json::serialize(msg);
            }
            return r;
        };
    }

    static Reply status(int code, std::string body = {}) {
        return [code, body = std::move(body)](const tools::web::HttpRequest&)
                   -> std::expected<tools::web::HttpResponse, std::string> {
            tools::web::HttpResponse r;
            r.status = code;
            r.body = body;
            return r;
        };
    }

    std::deque<Reply> replies;
    std::chrono::milliseconds delay{0}; // the next reply takes this long
    std::vector<tools::web::HttpRequest> requests;
};

inline std::string header_value(const tools::web::Headers& h, std::string_view name) {
    for (const auto& [k, v] : h) {
        if (k == name) {
            return v;
        }
    }
    return {};
}

} // namespace lol::test
