#pragma once

// Production Transport: forwards to the shared net::HttpsClient (one connection pool per process).

#include "lol/provider/seams.hpp"

namespace lol::provider {

class NetTransport final : public Transport {
public:
    explicit NetTransport(net::HttpsClient& client) : client_(client) {}

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    request(net::Request request) override;

    boost::asio::awaitable<std::expected<net::Response, net::Error>>
    stream(net::Request request, std::function<bool(std::span<const char>)> on_chunk) override;

private:
    net::HttpsClient& client_;
};

} // namespace lol::provider
