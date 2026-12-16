#pragma once

#include "lol/net/https_client.hpp"
#include "lol/tools/web/http.hpp"

namespace lol::app {

// tools::web::Http (fetch, web_search, MCP over HTTP) on net's HTTPS client: one pooled client
// for the session, with the proxy from the environment (net keeps it off unless passed in).
class NetWebHttp final : public tools::web::Http {
public:
    explicit NetWebHttp(net::HttpsClient& client) : client_(client) {}

    boost::asio::awaitable<std::expected<tools::web::HttpResponse, std::string>>
    request(tools::web::HttpRequest request) override;

private:
    net::HttpsClient& client_;
};

// The method name tools use ("GET", "post") as net's enum; nullopt for anything else.
[[nodiscard]] std::optional<net::Method> method_from(std::string_view name);

} // namespace lol::app
