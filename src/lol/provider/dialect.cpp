#include "lol/provider/dialect.hpp"

#include "lol/provider/dialect_util.hpp"

namespace lol::provider {

net::Request encode(const Endpoint& endpoint, const Request& request) {
    switch (endpoint.dialect) {
    case Dialect::anthropic:
        return encode_anthropic(endpoint, request);
    case Dialect::openai_responses:
        return encode_openai_responses(endpoint, request);
    case Dialect::openai_chat:
        break;
    }
    return encode_openai_chat(endpoint, request);
}

std::unique_ptr<Decoder> make_decoder(Dialect dialect) {
    switch (dialect) {
    case Dialect::anthropic:
        return detail::make_anthropic_decoder();
    case Dialect::openai_responses:
        return detail::make_openai_responses_decoder();
    case Dialect::openai_chat:
        break;
    }
    return detail::make_openai_chat_decoder();
}

} // namespace lol::provider
