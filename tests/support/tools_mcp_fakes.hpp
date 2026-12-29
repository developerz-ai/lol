#pragma once

// Test doubles for the MCP client: an in-memory CatalogCache, a scripted web::Http, the python3
// fake stdio server (tests/fixtures/mcp/fake_server.py) and a scripted ulsp (fake_ulsp.py).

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

#include <algorithm>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace lol::test {

inline std::filesystem::path mcp_fixture(std::string_view name) {
    return std::filesystem::path(LOL_SOURCE_DIR) / "tests" / "fixtures" / "mcp" / name;
}

// Empty when python3 is not installed (the stdio tests SKIP then).
inline std::filesystem::path python3() {
    return tools::find_program("python3");
}

inline tools::mcp::ServerConfig fake_stdio(std::string name, tools::mcp::KeyValues env = {}) {
    tools::mcp::ServerConfig c;
    c.name = std::move(name);
    c.kind = tools::mcp::Kind::stdio;
    c.command = python3().string();
    c.args = {mcp_fixture("fake_server.py").string()};
    c.env = std::move(env);
    return c;
}

// A `ulsp` program in `dir` that answers from a script (tests/fixtures/mcp/fake_ulsp.py).
class FakeUlsp {
public:
    explicit FakeUlsp(const std::filesystem::path& dir)
        : program_(dir / "ulsp"), script_(dir / "ulsp.json") {
        say({});
        std::ofstream(program_) << "#!/bin/sh\nFAKE_ULSP='" << script_.string() << "' exec '"
                                << python3().string() << "' '"
                                << mcp_fixture("fake_ulsp.py").string() << "'\n";
        std::filesystem::permissions(program_, std::filesystem::perms::owner_all);
    }

    // From its next request on. Renamed into place: the server may be reading it.
    void say(const boost::json::object& script) const {
        const auto fresh = script_.string() + ".new";
        std::ofstream(fresh) << boost::json::serialize(script);
        std::filesystem::rename(fresh, script_);
    }

    void answers(boost::json::object answers) const { say({{"answers", std::move(answers)}}); }

    // What it was asked, `<tool> <symbol>` each; `pid <n>` for each start.
    [[nodiscard]] std::vector<std::string> calls() const { return column(0); }

    // The repository each of them was about; "" for a start.
    [[nodiscard]] std::vector<std::string> repositories() const { return column(1); }

    [[nodiscard]] const std::filesystem::path& program() const { return program_; }

    [[nodiscard]] tools::mcp::ServerConfig config(std::string name = "ulsp") const {
        tools::mcp::ServerConfig c;
        c.name = std::move(name);
        c.command = program_.string();
        c.args = {"serve", "--mcp"};
        return c;
    }

private:
    [[nodiscard]] std::vector<std::string> column(int n) const {
        std::vector<std::string> out;
        std::ifstream in(script_.string() + ".calls");
        for (std::string line; std::getline(in, line);) {
            const auto tab = std::min(line.find('\t'), line.size());
            out.push_back(n == 0 ? line.substr(0, tab)
                                 : line.substr(std::min(tab + 1, line.size())));
        }
        return out;
    }

    std::filesystem::path program_;
    std::filesystem::path script_;
};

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
            const auto awaited =
                co_await t.async_wait(boost::asio::as_tuple(boost::asio::use_awaitable));
            const auto& [ec] = awaited;
            if (ec) {
                co_return std::unexpected("request cancelled"); // as net's client: no throw
            }
        }
        co_return reply(req);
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
