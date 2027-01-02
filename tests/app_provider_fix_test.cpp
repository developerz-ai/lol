// What a user is told to do about a provider that gave no list: the key, the url, the way there or
// the provider itself, each with a command that changes it.

#include "lol/app/provider_fix.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <string>
#include <string_view>
#include <utility>

using lol::app::no_list;
using lol::config::Provider;
using lol::provider::Error;
using lol::provider::ErrorKind;
using lol::provider::from_net;

namespace {

const Provider kEnv{.name = "env.anthropic",
                    .profile = "env",
                    .url = "https://api.anthropic.com",
                    .key = "$ANTHROPIC_API_KEY"};
const Provider kWork{
    .name = "work", .profile = {}, .url = "https://llm.example/v1", .key = "k-secret-value"};

Error http(int status, std::string body = {}) {
    return {.kind = ErrorKind::http, .status = status, .message = "no", .body = std::move(body)};
}

Error lost() {
    return {.kind = ErrorKind::transport, .message = "connect failed: Connection refused"};
}

std::string fix(const Provider& p, const Error& e, const lol::net::ProxyConfig& proxy = {}) {
    return no_list(p, e, proxy).fix();
}

} // namespace

TEST_CASE("app: a refused key is fixed where it is set", "[app]") {
    for (const int status : {401, 403}) {
        CHECK(no_list(kEnv, http(status), {}).key);
        CHECK(fix(kEnv, http(status)) ==
              "export ANTHROPIC_API_KEY=… (a key that works), or: lol connect "
              "https://api.anthropic.com");
        CHECK(fix(kWork, http(status)) == "lol connect https://llm.example/v1");
    }
    auto named = kWork;
    named.key = "$WORK_KEY";
    CHECK(fix(named, http(401)) ==
          "export WORK_KEY=… (a key that works), or: lol connect https://llm.example/v1");
    CHECK(fix(named, {.kind = ErrorKind::unset, .message = "key $WORK_KEY is not set"}) ==
          "export WORK_KEY=… (a key that works), or: lol connect https://llm.example/v1");
    named.profile = "work"; // the command then says which one
    CHECK(fix(named, http(401)) ==
          "export WORK_KEY=… (a key that works), or: lol connect https://llm.example/v1 work");
    named.profile.clear();
    named.key = "!pass show work";
    CHECK(fix(named, {.kind = ErrorKind::key, .message = "a `!command` key exited 1"}) ==
          "run its key command in a shell to see why, or: lol connect https://llm.example/v1");
    // A url can hold a password, or a key in its query.
    named.url = "https://me:hunter2@llm.example:443/?api-key=hunter3";
    named.key = "k";
    CHECK(fix(named, http(401)) == "lol connect https://llm.example");
}

TEST_CASE("app: what came from lol on the web is put right on its page", "[app]") {
    // Failure first: it named `lol connect` or `lol init`, which both refuse to change it here.
    auto paged = kWork;
    paged.from_web = true;
    for (const auto& error : {http(401),
                              http(403),
                              Error{.kind = ErrorKind::broken,
                                    .message = "header 'authorization' holds a line break"}}) {
        const auto none = no_list(paged, error, {});
        CHECK(none.key);
        CHECK(none.change == "change its key in lol on the web, under Providers");
        CHECK_FALSE(none.fix().contains("lol connect"));
    }
    const auto url = fix(paged, http(404));
    CHECK(url.ends_with("or: change its url in lol on the web, under Providers"));
    CHECK_FALSE(url.contains("lol init"));
}

TEST_CASE("app: a key that cannot be sent is the key's fault, not the url's", "[app]") {
    const auto none = no_list(kEnv,
                              {.kind = ErrorKind::broken,
                               .message = "header 'authorization' holds a line break or a NUL"},
                              {});
    CHECK(none.key);
    CHECK(none.fix().starts_with("the key holds a line break"));
    CHECK(none.fix().contains("export ANTHROPIC_API_KEY="));
}

TEST_CASE("app: the key is not blamed for a wrong url", "[app]") {
    for (const auto& error : {http(404),
                              http(200),
                              Error{.kind = ErrorKind::broken, .message = "too many redirects"}}) {
        const auto none = no_list(kWork, error, {});
        CHECK_FALSE(none.key);
        CHECK(none.fix().contains("its url must be that of an API"));
        CHECK(none.fix().ends_with("or: lol init, then: r work"));
        CHECK(fix(kEnv, error).ends_with("or: export ANTHROPIC_BASE_URL=…, or unset it"));
    }
    // Refused before it was asked: plain http to another machine.
    auto plain = kWork;
    plain.url = "http://llm.example/v1";
    CHECK_FALSE(no_list(plain, {.kind = ErrorKind::config, .message = "must use https"}, {}).key);
}

TEST_CASE("app: only a url that can be changed is told to be", "[app]") {
    const auto env = [](std::string name, std::string url, std::string key) {
        return Provider{.name = "env." + std::move(name),
                        .profile = "env",
                        .url = std::move(url),
                        .key = std::move(key)};
    };
    // A page in the place of the API, as a hotel's network sends it. These have no url to set.
    for (const auto& p : {env("openrouter", "https://openrouter.ai/api/v1", "$OPENROUTER_API_KEY"),
                          env("zai", "https://api.z.ai/api/coding/paas/v4", "$ZAI_API_KEY")}) {
        for (const int status : {200, 404}) {
            const auto none = no_list(p, http(status), {});
            CHECK(none.change.empty());
            CHECK_FALSE(none.fix().contains("BASE_URL"));
            CHECK(none.fix().ends_with("curl -I " + p.url));
        }
    }
    CHECK(fix(env("openai", "https://api.openai.com/v1", "$OPENAI_API_KEY"), http(404))
              .ends_with("or: export OPENAI_BASE_URL=…, or unset it"));
    CHECK(fix(env("anthropic", "https://gateway.example", "$ANTHROPIC_AUTH_TOKEN"), http(404))
              .ends_with("or: export ANTHROPIC_BASE_URL=…, or unset it"));
}

TEST_CASE("app: no answer sends the user to the network, the proxy or the local server", "[app]") {
    CHECK(fix(kWork, lost()) == "check the network and the url: curl -I https://llm.example");
    // A proxy's url can hold a password: only where it is gets said.
    const auto proxied = fix(kWork, lost(), {.https = "http://me:hunter2@proxy.example:3128"});
    CHECK(proxied.contains("http://proxy.example:3128"));
    CHECK(proxied.contains("export NO_PROXY=llm.example"));
    CHECK_FALSE(proxied.contains("hunter2"));
    CHECK(fix(kWork, lost(), {.https = "socks5://127.0.0.1:1080"}).contains("HTTPS_PROXY"));
    const Provider local{
        .name = "ollama", .profile = {}, .url = "http://localhost:11434/v1", .key = {}};
    CHECK(fix(local, lost()) == "start the server at http://localhost:11434 (ollama: ollama "
                                "serve), or: lol init, then: r ollama");
}

TEST_CASE("app: a certificate that is refused is not blamed on the network or the proxy", "[app]") {
    const auto code = GENERATE(lol::net::Code::tls, lol::net::Code::trust);
    const lol::net::Error missing{.code = code,
                                  .message = "cannot load CA certificates from '/no/ca.pem'",
                                  .fix = "correct SSL_CERT_FILE, or unset it"};
    const auto error = from_net(missing, "work");
    CHECK(fix(kWork, error, {.https = "http://proxy.example:3128"}) == missing.fix);
    CHECK(no_list(kWork, error, {}).why == missing.message); // what to do is said once, behind it
    // Of anything else net's fix stays where it is: what helps depends on the provider.
    CHECK(from_net({.code = lol::net::Code::connect, .message = "x", .fix = "y"}, "work")
              .fix.empty());
}

TEST_CASE("app: a provider that is down or wants money is not a setup to change", "[app]") {
    for (const int status : {429, 500, 503}) {
        const auto none = no_list(kWork, http(status), {});
        CHECK(none.fix().contains("try again in a few minutes"));
        CHECK_FALSE(none.key);
        CHECK_FALSE(none.fix().contains("lol init"));
    }
    CHECK(fix(kWork, http(402)).starts_with("add credit where the key comes from"));
    CHECK(fix(kWork, http(400, "Your credit balance is too low")).starts_with("add credit"));
}

TEST_CASE("app: why a list failed names neither the provider twice nor its key", "[app]") {
    auto error = http(401);
    error.provider = "work";
    const auto none = no_list(kWork, error, {});
    CHECK(none.why == "401 no");
    CHECK_FALSE((none.why + none.fix()).contains(kWork.key));
}
