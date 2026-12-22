#include "lol/app/web_http.hpp"

#include "lol/net/decode.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <string>
#include <string_view>

namespace lol::app {

namespace {

std::string describe(const net::Error& error) {
    if (error.fix.empty()) {
        return error.message;
    }
    return std::format("{} ({})", error.message, error.fix);
}

bool iequals(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) ==
               std::tolower(static_cast<unsigned char>(y));
    });
}

// The statuses a caller that follows redirects itself acts on (fetch.cpp's is_redirect).
bool is_redirect(int status) {
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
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
                     .follow_redirects = request.follow_redirects};
    out.headers.reserve(request.headers.size());
    for (auto& [name, value] : request.headers) {
        out.headers.push_back(net::Header{.name = std::move(name), .value = std::move(value)});
    }
    // open() + read(): the caller's max_body bounds what is transferred and buffered, decoded or
    // not, not only what is returned (the client's own cap is far larger).
    auto stream = co_await client_.open(std::move(out));
    if (!stream) {
        co_return std::unexpected(describe(stream.error()));
    }
    tools::web::HttpResponse in{
        .status = static_cast<int>(stream->status()), .headers = {}, .body = {}};
    in.headers.reserve(stream->headers().size());
    for (const auto& h : stream->headers()) {
        in.headers.emplace_back(h.name, h.value);
    }
    if (!stream->has_body()) {
        co_return in; // a HEAD, a 304: its length and coding are those of what a GET would bring
    }
    if (!request.follow_redirects && is_redirect(in.status) && !in.header("location").empty()) {
        co_return in; // the caller follows it: its body is never read (closing drops it)
    }
    const auto too_large = std::format("response body over {} bytes", request.max_body);
    const auto length = stream->content_length();
    if (length && *length > request.max_body) {
        co_return std::unexpected(too_large); // closing the stream drops the connection
    }
    std::string codings; // of every such line: a second one names one more layer
    for (const auto& value : in.headers_named("content-encoding")) {
        codings.append(codings.empty() ? "" : ", ").append(value);
    }
    const auto coding = net::coding_of(codings);
    if (!coding) {
        co_return std::unexpected(describe(coding.error()));
    }
    if (*coding == net::Coding::identity && length) {
        in.body.reserve(static_cast<std::size_t>(*length));
    }
    net::BodyDecoder decoder(*coding);
    std::size_t wire = 0; // encoded bytes: the decoder caps only what they decode to
    for (;;) {
        auto chunk = co_await stream->read();
        if (!chunk) {
            co_return std::unexpected(describe(chunk.error()));
        }
        if (chunk->empty()) {
            break;
        }
        wire += chunk->size();
        if (wire > request.max_body) {
            co_return std::unexpected(too_large);
        }
        if (auto r = decoder.write({chunk->data(), chunk->size()}, in.body, request.max_body); !r) {
            co_return std::unexpected(describe(r.error()));
        }
    }
    if (auto r = decoder.finish(in.body, request.max_body); !r) {
        co_return std::unexpected(describe(r.error()));
    }
    if (*coding != net::Coding::identity) {
        // The body is decoded: its encoding and wire length no longer describe it.
        std::erase_if(in.headers, [](const auto& h) {
            return iequals(h.first, "content-encoding") || iequals(h.first, "content-length");
        });
    }
    co_return in;
}

} // namespace lol::app
