#pragma once

// Test doubles for the web tools: a scripted Http (url → responses, records every request, counts
// concurrency per host) and a fixed-answer Summarizer.

#include "lol/tools/web/cookies.hpp"
#include "lol/tools/web/http.hpp"
#include "lol/tools/web/summarizer.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace lol::test {

inline std::string web_fixture(std::string_view name) {
    const auto path =
        std::filesystem::path(__FILE__).parent_path().parent_path() / "fixtures" / "web" / name;
    const std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

inline tools::web::HttpResponse response(int status,
                                         std::string body,
                                         tools::web::Headers headers = {
                                             {"Content-Type", "text/html; charset=utf-8"}}) {
    return tools::web::HttpResponse{
        .status = status, .headers = std::move(headers), .body = std::move(body)};
}

class ScriptedHttp final : public tools::web::Http {
public:
    struct Route {
        std::vector<tools::web::HttpResponse> responses; // consumed in order; the last one repeats
        std::string error;                               // a transport error instead
        std::chrono::milliseconds delay{0};
        std::size_t served = 0;
    };

    std::map<std::string, Route> routes;
    std::vector<tools::web::HttpRequest> requests;
    int in_flight = 0;
    int max_in_flight = 0;
    std::map<std::string, int> host_in_flight;
    std::map<std::string, int> host_max;

    void on(std::string url, tools::web::HttpResponse r, std::chrono::milliseconds delay = {}) {
        auto& route = routes[std::move(url)];
        route.responses.push_back(std::move(r));
        route.delay = delay;
    }

    [[nodiscard]] std::size_t count(std::string_view url) const {
        return static_cast<std::size_t>(
            std::ranges::count_if(requests, [url](const auto& r) { return r.url == url; }));
    }

    boost::asio::awaitable<std::expected<tools::web::HttpResponse, std::string>>
    request(tools::web::HttpRequest req) override {
        requests.push_back(req);
        const auto host = tools::web::split_url(req.url).value_or(tools::web::UrlParts{}).host;
        max_in_flight = std::max(max_in_flight, ++in_flight);
        host_max[host] = std::max(host_max[host], ++host_in_flight[host]);
        auto it = routes.find(req.url);
        boost::system::error_code ec;
        if (it != routes.end() && it->second.delay.count() > 0) {
            boost::asio::steady_timer t(co_await boost::asio::this_coro::executor,
                                        it->second.delay);
            std::tie(ec) = co_await t.async_wait(boost::asio::as_tuple(boost::asio::use_awaitable));
        }
        --in_flight;
        --host_in_flight[host];
        if (ec) {
            co_return std::unexpected("request cancelled"); // as net's client: an error, no throw
        }
        if (it == routes.end()) {
            co_return response(404, "not found");
        }
        auto& route = it->second;
        if (!route.error.empty()) {
            co_return std::unexpected(route.error);
        }
        const auto i = std::min(route.served++, route.responses.size() - 1);
        co_return route.responses[i];
    }
};

class FakeSummarizer final : public tools::Summarizer {
public:
    std::string reply = "the answer";
    std::vector<std::string> questions;

    boost::asio::awaitable<std::expected<std::string, std::string>>
    answer(std::string_view question, std::string_view /*page*/) override {
        questions.emplace_back(question);
        co_return reply;
    }
};

} // namespace lol::test
