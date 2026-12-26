// `lol init <url>` with the real binary against a router that signs in (decision 026): with nobody
// at a terminal, and with a Ctrl-C or a hangup while it waits.
#include "lol/os/places.hpp"

#include "support/fake_provider.hpp"
#include "support/lol.hpp"
#include "support/temp_dir.hpp"
#include <sys/stat.h>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

using namespace lol::e2e;
using namespace std::chrono_literals;

namespace {

constexpr std::string_view kKey = "mar_live_e2e0123456789";

// A router whose person approves at the second ask, or once `approves` is set.
struct Router {
    std::shared_ptr<std::atomic<int>> asks = std::make_shared<std::atomic<int>>(0);
    std::shared_ptr<std::atomic<bool>> approves;
    std::unique_ptr<FakeProvider> server;

    explicit Router(bool approving) : approves(std::make_shared<std::atomic<bool>>(approving)) {
        auto started = FakeProvider::start([asks = asks,
                                            approves = approves](const HttpRequest& request) {
            const auto origin = "http://" + request.header("host");
            if (request.target == "/.well-known/oauth-authorization-server") {
                return HttpResponse{
                    .body = std::format(
                        R"({{"device_authorization_endpoint":"{0}/v1/connect/device",)"
                        R"("token_endpoint":"{0}/v1/connect/token","grant_types_supported":)"
                        R"(["urn:ietf:params:oauth:grant-type:device_code"]}})",
                        origin)};
            }
            if (request.target == "/v1/connect/device") {
                return HttpResponse{
                    .body = std::format(R"({{"device_code":"dev-e2e","user_code":"WDJB-MJHT",)"
                                        R"("verification_uri":"{0}/connect",)"
                                        R"("verification_uri_complete":)"
                                        R"("{0}/connect?code=WDJB-MJHT",)"
                                        R"("expires_in":600,"interval":1}})",
                                        origin)};
            }
            if (request.target == "/v1/connect/token") {
                if (++*asks < 2 || !*approves) {
                    return HttpResponse{.status = 400,
                                        .body = R"({"error":"authorization_pending"})"};
                }
                return HttpResponse{
                    .body = std::format(R"({{"access_token":"{}","token_type":"Bearer"}})", kKey)};
            }
            const auto bearer = std::format("Bearer {}", kKey);
            if (request.target.starts_with("/v1/models") &&
                (request.header("authorization") == bearer ||
                 request.header("x-api-key") == kKey)) {
                return HttpResponse{
                    .body = R"({"object":"list","data":[{"id":"glm-5.4","object":"model"}]})"};
            }
            return HttpResponse{.status = 401, .body = R"({"error":{"message":"no"}})"};
        });
        REQUIRE(started.has_value());
        server = std::move(*started);
    }
};

std::string text_of(const std::filesystem::path& file) {
    std::ifstream in{file};
    return {std::istreambuf_iterator<char>{in}, {}};
}

std::filesystem::path install_fake_opener(LolWorld& world) {
    const auto bin = world.home() / "bin";
    const auto opener = bin / lol::os::kOpener;
    INFO("fake opener: " << opener);
    std::error_code error;
    std::filesystem::create_directories(bin, error);
    REQUIRE_FALSE(error);
    std::ofstream script{opener};
    script << "#!/bin/sh\nprintf '%s\\n' \"$#:$1\" > \"$0.opened\"\n";
    script.close();
    REQUIRE(script.good());
    std::filesystem::permissions(opener, std::filesystem::perms::owner_all, error);
    REQUIRE_FALSE(error);
    world.path_first(bin);
    world.set("DISPLAY=:0");
    auto opened = opener;
    opened += ".opened";
    return opened;
}

} // namespace

TEST_CASE("e2e: lol init <url> signs in to a router without a terminal", "[e2e]") {
    const Router router{true};
    const TempDir cwd{"connect"};
    LolWorld world{router.server->base_url()};
    world.set("ANTHROPIC_API_KEY=");
    const auto config = world.home() / ".lol" / "config.toml";
    for (const bool known : {false, true}) {
        INFO("configured before: " << known);
        const auto ran = world.run(cwd.path(), {"init", router.server->base_url()});
        REQUIRE(ran.has_value());
        INFO(show(*ran));
        CHECK(ran->exit.code == 0);
        CHECK(ran->err.contains(router.server->base_url() + "/connect?code=WDJB-MJHT\n"));
        CHECK(ran->err.contains("the page shows the code WDJB-MJHT · valid for 10 min"));
        CHECK(ran->err.contains("✓ local: 1 models (glm-5.4)"));
        CHECK(ran->err.contains("name [local]") != known);
        CHECK_FALSE((ran->out + ran->err).contains("mar_live"));
        const auto saved = text_of(config);
        CHECK(saved.contains("\n[local]\n"));
        CHECK(saved.find("\n[") == saved.rfind("\n[")); // the one provider
        CHECK(saved.contains(kKey));
        struct stat st{};
        REQUIRE(::stat(config.c_str(), &st) == 0);
        CHECK((st.st_mode & 0777) == 0600);
    }
    // The key works for what follows, and a refused one names the way back here.
    const auto listed = world.run(cwd.path(), {"models"});
    REQUIRE(listed.has_value());
    CHECK(listed->out == "local/glm-5.4\n");
    const auto used = world.run(cwd.path(), {"use"});
    REQUIRE(used.has_value());
    CHECK(used->out.contains("local/glm-5.4"));
}

TEST_CASE("e2e: lol connect <url> <profile> asks nothing, on a terminal too", "[e2e]") {
    const Router work{true};
    const Router home{true};
    const TempDir cwd{"connect"};
    LolWorld world{work.server->base_url()};
    world.set("ANTHROPIC_API_KEY=");
    const auto opened = install_fake_opener(world);
    // A PTY alone can open a browser on macOS, even without screen variables.
    world.set("SSH_CONNECTION=192.0.2.1 5 192.0.2.2 22");
    for (const auto& [router, profile] : {std::pair{&work, "work"}, std::pair{&home, "home"}}) {
        INFO("profile: " << profile);
        auto lol = world.start(
            cwd.path(), {"connect", router->server->base_url() + "/", profile}, /*pty=*/true);
        REQUIRE(lol.has_value());
        const auto exit = lol->wait(30s); // nothing is typed
        INFO(lol->out());
        REQUIRE(exit.has_value());
        CHECK(exit.value_or(Exit{}).code == 0);
        CHECK(lol->out().contains("in any browser")); // SSH prevents opening a local browser
        CHECK_FALSE(lol->out().contains("your browser opens"));
        CHECK(lol->out().contains(router->server->base_url() + "/connect?code=WDJB-MJHT"));
        CHECK_FALSE(std::filesystem::exists(opened));
    }
    const auto saved = text_of(world.home() / ".lol" / "config.toml");
    CHECK(saved.contains("[work.router]"));
    CHECK(saved.contains("[home.router]"));
    const auto listed = world.run(cwd.path(), {"models"});
    REQUIRE(listed.has_value());
    CHECK(listed->out == "work.router/glm-5.4\nhome.router/glm-5.4\n");
    const auto used = world.run(cwd.path(), {"use"}); // the first one's model is the default
    REQUIRE(used.has_value());
    CHECK(used->out.contains("* work"));
}

TEST_CASE("e2e: lol connect opens the browser where there is a screen", "[e2e]") {
    const Router router{true};
    const TempDir cwd{"connect"};
    LolWorld world{router.server->base_url()};
    const auto opened = install_fake_opener(world);
    const auto link = router.server->base_url() + "/connect?code=WDJB-MJHT";
    SECTION("here") {
        auto lol =
            world.start(cwd.path(), {"connect", router.server->base_url(), "work"}, /*pty=*/true);
        REQUIRE(lol.has_value());
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        const auto exit = lol->wait(30s);
        INFO(lol->out());
        CHECK(exit.value_or(Exit{.code = -1}).code == 0);
        CHECK(lol->out().contains("your browser opens"));
        CHECK(lol->out().contains(link)); // all the same: it may be another browser's
        // The opener runs in the background; the newline marks a complete record.
        const auto remaining = std::chrono::floor<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        std::string record;
        REQUIRE(lol->read_until(remaining, [&] {
            record = text_of(opened);
            return record.ends_with('\n');
        }));
        CHECK(record == "1:" + link + "\n");
    }
    SECTION("over ssh there is nobody to see it") {
        world.set("SSH_CONNECTION=192.0.2.1 5 192.0.2.2 22");
        auto lol =
            world.start(cwd.path(), {"connect", router.server->base_url(), "work"}, /*pty=*/true);
        REQUIRE(lol.has_value());
        CHECK(lol->wait(30s).value_or(Exit{.code = -1}).code == 0);
        CHECK(lol->out().contains("in any browser"));
        CHECK_FALSE(std::filesystem::exists(opened));
    }
}

TEST_CASE("e2e: Ctrl-C while lol init waits for a sign-in says so and saves nothing", "[e2e]") {
    const Router router{false};
    const TempDir cwd{"connect"};
    LolWorld world{router.server->base_url()};
    world.set("ANTHROPIC_API_KEY=");
    auto lol = world.start(cwd.path(), {"init", router.server->base_url()}, /*pty=*/true);
    REQUIRE(lol.has_value());
    REQUIRE(lol->wait_for_output("  name [local]", 30s));
    REQUIRE(lol->write("\r"));
    REQUIRE(lol->read_until(30s, [&] { return router.asks->load() > 0; }));
    REQUIRE(lol->write("\x03"));
    const auto exit = lol->wait(30s);
    INFO(lol->out());
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 1);
    CHECK(lol->out().contains("\nlol: sign-in cancelled; nothing saved"));
    CHECK(lol->out().contains("fix: lol connect " + router.server->base_url()));
    CHECK_FALSE(std::filesystem::exists(world.home() / ".lol" / "config.toml"));
}

TEST_CASE("e2e: lol init that was told to ignore a hangup signs in through one", "[e2e]") {
    const Router router{false};
    const TempDir cwd{"connect"};
    LolWorld world{router.server->base_url()};
    world.set("ANTHROPIC_API_KEY=");
    // As `nohup lol init <url> &` starts it.
    auto lol = Child::spawn(SpawnOptions{.argv = {"/bin/sh",
                                                  "-c",
                                                  "trap '' HUP; exec \"$0\" \"$@\"",
                                                  lol_binary().string(),
                                                  "init",
                                                  router.server->base_url()},
                                         .cwd = cwd.path(),
                                         .env = world.env(),
                                         .stdin_data = {}});
    REQUIRE(lol.has_value());
    REQUIRE(lol->read_until(30s, [&] { return router.asks->load() > 0; }));
    lol->signal(SIGHUP);
    const int before = router.asks->load();
    CHECK(lol->read_until(30s, [&] { return router.asks->load() > before; }));
    *router.approves = true;
    const auto exit = lol->wait(30s);
    INFO(lol->err());
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0);
    CHECK(text_of(world.home() / ".lol" / "config.toml").contains(kKey));
}
