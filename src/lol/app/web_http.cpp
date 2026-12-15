#include "lol/app/web_http.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <string>

namespace lol::app {

std::optional<net::Method> method_from(std::string_view name) {
    std::string upper{name};
    std::ranges::transform(
        upper, upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    if (upper == "GET") {
        return net::Method::get;
    }
    if (upper == "HEAD") {
        return net::Method::head;
    }
    if (upper == "POST") {
        return net::Method::post;
    }
    if (upper == "PUT") {
        return net::Method::put;
    }
    if (upper == "PATCH") {
        return net::Method::patch;
    }
    if (upper == "DELETE") {
        return net::Method::delete_;
    }
    return std::nullopt;
}

boost::asio::awaitable<std::expected<tools::web::HttpResponse, std::string>>
NetWebHttp::request(tools::web::HttpRequest request) {
    const auto method = method_from(request.method);
    if (!method) {
        co_return std::unexpected(std::format("unsupported HTTP method {}", request.method));
    }
    net::Request out{.method = *method,
                     .url = std::move(request.url),
                     .headers = {},
                     .body = std::move(request.body),
                     .idle_timeout = request.idle_timeout,
                     .follow_redirects = true};
    out.headers.reserve(request.headers.size());
    for (auto& [name, value] : request.headers) {
        out.headers.push_back(net::Header{.name = std::move(name), .value = std::move(value)});
    }
    auto response = co_await client_.request(std::move(out));
    if (!response) {
        auto message = response.error().message;
        if (!response.error().fix.empty()) {
            message += " (" + response.error().fix + ")";
        }
        co_return std::unexpected(std::move(message));
    }
    if (response->body.size() > request.max_body) {
        co_return std::unexpected(std::format("response body over {} bytes", request.max_body));
    }
    tools::web::HttpResponse in{.status = static_cast<int>(response->status),
                                .headers = {},
                                .body = std::move(response->body)};
    in.headers.reserve(response->headers.size());
    for (auto& h : response->headers) {
        in.headers.emplace_back(std::move(h.name), std::move(h.value));
    }
    co_return in;
}

} // namespace lol::app
