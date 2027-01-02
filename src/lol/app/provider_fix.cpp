#include "lol/app/provider_fix.hpp"

#include "lol/config/env_profile.hpp"

#include <format>
#include <utility>

namespace lol::app {

namespace {

bool from_env(const config::Provider& p) {
    return p.profile == config::kEnvProfile;
}

// Where `what` of a provider is changed that lol on the web wrote: here it is refused (web_owns).
std::string on_its_page(std::string_view what) {
    return std::format("change its {} in lol on the web, under Providers", what);
}

std::string change_key(const config::Provider& p) {
    if (p.from_web) {
        return on_its_page("key");
    }
    const auto again = connect_command(p.url, from_env(p) ? std::string_view{} : p.profile);
    return p.key.starts_with('$')
               ? std::format("export {}=… (a key that works), or: {}", p.key.substr(1), again)
               : again;
}

// Empty for a provider of the environment whose url is fixed (OpenRouter, Z.ai).
std::string change_url(const config::Provider& p) {
    if (p.from_web) {
        return on_its_page("url");
    }
    if (!from_env(p)) {
        return std::format("lol init, then: r {}", p.name);
    }
    const bool anthropic = p.key.starts_with("$ANTHROPIC_");
    if (!anthropic && p.key != "$OPENAI_API_KEY") {
        return {};
    }
    return std::format("export {}=…, or unset it",
                       anthropic ? "ANTHROPIC_BASE_URL" : "OPENAI_BASE_URL");
}

// No answer at all: the way there, before the url itself.
void see_to_network(NoList& out, const config::Provider& p, const net::ProxyConfig& proxy) {
    const auto url = net::parse_url(p.url);
    if (!url) {
        out.change = change_url(p);
        return;
    }
    const auto through = net::proxy_for(proxy, *url);
    if (!through) {
        out.look = "set HTTPS_PROXY to an http:// or https:// proxy, or unset it";
    } else if (*through) { // its origin only: a proxy's url can hold a password
        out.look = std::format("lol went through the proxy {}: check HTTPS_PROXY, or go around "
                               "it: export NO_PROXY={}",
                               shown_origin(**through),
                               url->host);
    } else if (!url->tls) {
        out.look = std::format("start the server at {} (ollama: ollama serve)", shown_origin(*url));
        out.change = change_url(p);
    } else {
        out.look = std::format("check the network and the url: curl -I {}", shown_origin(*url));
    }
}

} // namespace

std::string shown_origin(const net::Url& url) {
    auto out = url.origin();
    const std::string_view usual = url.tls ? ":443" : ":80";
    if (out.ends_with(usual)) {
        out.resize(out.size() - usual.size());
    }
    return out;
}

std::string connect_command(std::string_view url, std::string_view profile) {
    const auto at = net::parse_url(url);
    if (!at) {
        return "lol init";
    }
    const auto path = at->target.substr(0, at->target.find('?'));
    return std::format("lol connect {}{}{}{}",
                       shown_origin(*at),
                       path == "/" ? "" : path,
                       profile.empty() ? "" : " ",
                       profile);
}

std::string NoList::fix() const {
    return look.empty() || change.empty() ? look + change : std::format("{}, or: {}", look, change);
}

NoList
no_list(const config::Provider& provider, provider::Error error, const net::ProxyConfig& proxy) {
    error.provider.clear(); // the caller names it
    error.model.clear();
    const auto fix = std::exchange(error.fix, {}); // it goes behind the reason, not into it
    NoList out{.why = provider::describe(error), .look = {}, .change = {}, .key = false};
    if (provider::out_of_credit(error)) {
        out.key = true;
        out.look = "add credit where the key comes from";
        out.change = "lol init (another provider)";
    } else if (error.message.starts_with("header '")) { // net refused to send it
        out.key = true;
        out.look = "the key holds a line break: copy it again, as one line";
        out.change = change_key(provider);
    } else if (error.status == 401 || error.status == 403) {
        out.key = true;
        out.change = change_key(provider);
    } else if (error.status == 408 || error.status == 429 || error.status >= 500) {
        out.look = "the provider is busy or down, not your setup: try again in a few minutes";
    } else if (error.kind == provider::ErrorKind::key || error.kind == provider::ErrorKind::unset) {
        out.key = true;
        out.look = provider.key.starts_with('!') ? "run its key command in a shell to see why" : "";
        out.change = change_key(provider);
    } else if (!fix.empty()) { // its certificate, not the network
        out.look = fix;
    } else if (error.kind == provider::ErrorKind::transport) {
        see_to_network(out, provider, proxy);
    } else {
        out.change = change_url(provider);
        out.look = out.change.empty()
                       ? std::format("something else answers in its place, such as a network's "
                                     "login page: curl -I {}",
                                     provider.url)
                       : "its url must be that of an API, such as https://openrouter.ai/api/v1";
    }
    return out;
}

} // namespace lol::app
