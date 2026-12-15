#include "lol/provider/net_transport.hpp"

#include <utility>

namespace lol::provider {

boost::asio::awaitable<std::expected<net::Response, net::Error>>
NetTransport::request(net::Request request) {
    co_return co_await client_.request(std::move(request));
}

boost::asio::awaitable<std::expected<net::Response, net::Error>>
NetTransport::stream(net::Request request, std::function<bool(std::span<const char>)> on_chunk) {
    co_return co_await client_.stream(std::move(request), std::move(on_chunk));
}

} // namespace lol::provider
