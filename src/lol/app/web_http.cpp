#include "lol/app/web_http.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <string>

namespace lol::app {

namespace {

std::string describe(const net::Error& error) {
    if (error.fix.empty()) {
        return error.message;
    }
    return std::format("{} ({})", error.message, error.fix);
}

} // namespace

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
    // open() + read(): the caller's max_body bounds what is transferred and buffered, not only
    // what is returned (the client's own cap is far larger).
    auto stream = co_await client_.open(std::move(out));
    if (!stream) {
        co_return std::unexpected(describe(stream.error()));
    }
    const auto too_large = std::format("response body over {} bytes", request.max_body);
    const auto length = stream->content_length();
    if (length && *length > request.max_body) {
        co_return std::unexpected(too_large); // closing the stream drops the connection
    }
    tools::web::HttpResponse in{
        .status = static_cast<int>(stream->status()), .headers = {}, .body = {}};
    if (length) {
        in.body.reserve(static_cast<std::size_t>(*length));
    }
    for (;;) {
        auto chunk = co_await stream->read();
        if (!chunk) {
            co_return std::unexpected(describe(chunk.error()));
        }
        if (chunk->empty()) {
            break;
        }
        if (chunk->size() > request.max_body - in.body.size()) {
            co_return std::unexpected(too_large);
        }
        in.body.append(chunk->data(), chunk->size());
    }
    in.headers.reserve(stream->headers().size());
    for (const auto& h : stream->headers()) {
        in.headers.emplace_back(h.name, h.value);
    }
    co_return in;
}

} // namespace lol::app
