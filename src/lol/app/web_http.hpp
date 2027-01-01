#pragma once

#include "lol/net/https_client.hpp"
#include "lol/tools/web/http.hpp"

namespace lol::app {

// tools::web::Http (fetch, web_search, MCP over HTTP) on net's HTTPS client: one pooled client
// for the session, with the proxy from the environment (net keeps it off unless passed in).
class NetWebHttp final : public tools::web::Http {
public:
    // `pages`: for what a person would look at in a browser (net::Request::close_ends_body), not
    // for the messages of a protocol.
    explicit NetWebHttp(net::HttpsClient& client, bool pages = false)
        : client_(client), pages_(pages) {}

    boost::asio::awaitable<std::expected<tools::web::HttpResponse, std::string>>
    request(tools::web::HttpRequest request) override;

private:
    net::HttpsClient& client_;
    bool pages_;
};

// The method name tools use ("GET", "post") as net's enum; nullopt for anything else.
[[nodiscard]] std::optional<net::Method> method_from(std::string_view name);

} // namespace lol::app
