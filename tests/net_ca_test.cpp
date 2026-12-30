// What a Mac's keychain says about trust (os/trust), and what lol makes of it. The entries are made
// up here: only the last case asks a real keychain.
#include "lol/net/ca.hpp"
#include "lol/net/https_client.hpp"
#include "lol/os/trust.hpp"

#include "support/net_fakes.hpp"
#include "support/process_state.hpp"
#include "support/temp_dir.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <expected>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace asio = boost::asio;
using namespace std::chrono_literals;
using lol::net::ClientOptions;
using lol::net::Code;
using lol::net::HttpsClient;
using lol::net::tls_trust;
using lol::net::TlsTrust;
using lol::os::TrustRecord;
using lol::os::TrustSetting;
using lol::test::ScopedEnv;
using lol::test::TempDir;
using lol::test::net::FakeServer;
using lol::test::net::http_response;
using lol::test::net::Received;
using lol::test::net::run;
using lol::test::net::Script;
using lol::test::net::Send;
using lol::test::net::TestCa;

using Settings = std::vector<TrustSetting>;
using Records = std::vector<TrustRecord>;

constexpr const char* kPolicy = "kSecTrustSettingsPolicy";
constexpr const char* kPolicyName = "kSecTrustSettingsPolicyName";
constexpr const char* kPolicyString = "kSecTrustSettingsPolicyString";
constexpr const char* kApplication = "kSecTrustSettingsApplication";
constexpr const char* kKeyUsage = "kSecTrustSettingsKeyUsage";
constexpr const char* kAllowedError = "kSecTrustSettingsAllowedError";
constexpr const char* kResult = "kSecTrustSettingsResult";

constexpr const char* kSsl = "1.2.840.113635.100.1.3";
constexpr const char* kSmime = "1.2.840.113635.100.1.8";
constexpr const char* kBasic = "1.2.840.113635.100.1.2";
constexpr const char* kExpired = "-2147409654"; // CSSMERR_TP_CERT_EXPIRED

// The word on one certificate that only the administrator said something about.
TlsTrust word(std::optional<Settings> settings) {
    const Records records{{.certificate = "der", .admin = true, .settings = std::move(settings)}};
    const auto words = tls_trust(records);
    REQUIRE(words.size() == 1);
    REQUIRE(words.contains("der"));
    return words.at("der");
}

Script ok() {
    return {Send{http_response(200, "ok", "Connection: close\r\n")}};
}

// A keychain whose service hangs until the test lets it answer. By itself it gives up after 5 s: a
// client that waits for it on its own I/O thread then fails the case, and does not hang it.
class HeldKeychain {
public:
    explicit HeldKeychain(Records records) { state_->records = std::move(records); }

    HeldKeychain(const HeldKeychain&) = delete;
    HeldKeychain& operator=(const HeldKeychain&) = delete;
    HeldKeychain(HeldKeychain&&) = delete;
    HeldKeychain& operator=(HeldKeychain&&) = delete;

    ~HeldKeychain() { release(); }

    // It owns what it touches: its thread may outlive the client and the test.
    [[nodiscard]] std::function<std::expected<Records, std::string>()> reader() const {
        return [state = state_]() -> std::expected<Records, std::string> {
            std::unique_lock lock(state->mutex);
            ++state->asked;
            state->gave_up = !state->changed.wait_for(lock, 5s, [&] { return state->released; });
            return state->records;
        };
    }

    void release() {
        {
            const std::scoped_lock lock(state_->mutex);
            state_->released = true;
        }
        state_->changed.notify_all();
    }

    [[nodiscard]] int asked() const {
        const std::scoped_lock lock(state_->mutex);
        return state_->asked;
    }

    [[nodiscard]] bool gave_up() const {
        const std::scoped_lock lock(state_->mutex);
        return state_->gave_up;
    }

private:
    struct State {
        std::mutex mutex;
        std::condition_variable changed;
        Records records;
        int asked = 0;
        bool released = false;
        bool gave_up = false;
    };

    std::shared_ptr<State> state_ = std::make_shared<State>();
};

// Whether the client asks the keychain in time. If not, the case fails with words, and its caller
// gives up: without an end it would wait for ever.
asio::awaitable<bool> is_asked(const HeldKeychain* keychain) {
    constexpr auto kLong = 20s;
    const auto deadline = std::chrono::steady_clock::now() + kLong;
    asio::steady_timer tick(co_await asio::this_coro::executor);
    while (keychain->asked() == 0) {
        if (std::chrono::steady_clock::now() >= deadline) {
            FAIL_CHECK("in " << kLong.count() << " s the client did not ask the keychain");
            co_return false;
        }
        tick.expires_after(1ms);
        co_await tick.async_wait(asio::use_awaitable);
    }
    co_return true;
}

asio::awaitable<void> get(HttpsClient* client, std::string url, std::optional<bool>* served) {
    const auto res = co_await client->request({.url = std::move(url)});
    *served = res.has_value();
}

// A keychain that answers at once.
std::function<std::expected<Records, std::string>()> keychain_of(Records records) {
    return [records = std::move(records)] { return std::expected<Records, std::string>(records); };
}

// "Never Trust", as Keychain Access writes it for every use.
TrustRecord denial_of(const std::string& pem) {
    return {
        .certificate = TestCa::der(pem), .admin = false, .settings = Settings{{{kResult, "3"}}}};
}

constexpr std::string_view kDenied = "TLS certificate of 127.0.0.1 rejected: a certificate in its "
                                     "chain is set to Never Trust in the keychain";

// The shell of who runs the tests may name certificates of its own.
ScopedEnv nothing_named() {
    return {{"SSL_CERT_FILE", ""}, {"SSL_CERT_DIR", ""}};
}

} // namespace

// ---- which entries count --------------------------------------------------------------

TEST_CASE("ca: a trust setting in doubt trusts nothing", "[net][ca]") {
    // They cannot be read at all, or a part of the one there is cannot.
    CHECK(word(std::nullopt) == TlsTrust::none);
    CHECK(word(Settings{{{kPolicy, "?"}, {kResult, "1"}}}) == TlsTrust::none);
    CHECK(word(Settings{{{kPolicy, kSsl}, {kPolicyName, "?"}, {kResult, "1"}}}) == TlsTrust::none);
    CHECK(word(Settings{{{kPolicy, kSsl}, {kResult, "?"}}}) == TlsTrust::none);
    CHECK(word(Settings{{{"?", "?"}}}) == TlsTrust::none);
    // A result nobody defined, and a condition lol does not know.
    CHECK(word(Settings{{{kPolicy, kSsl}, {kResult, "0"}}}) == TlsTrust::none);
    CHECK(word(Settings{{{kPolicy, kSsl}, {kResult, "17"}}}) == TlsTrust::none);
    CHECK(word(Settings{{{kPolicy, kSsl}, {"kSecTrustSettingsNew", "1"}, {kResult, "1"}}}) ==
          TlsTrust::none);
}

TEST_CASE("ca: trust for another use, one host or one program is no trust in a CA", "[net][ca]") {
    CHECK(word(Settings{{{kPolicy, kSmime}, {kResult, "1"}}}) == TlsTrust::none);
    CHECK(word(Settings{{{kPolicy, kBasic}, {kResult, "1"}}}) == TlsTrust::none);
    CHECK(word(Settings{{{kPolicy, kSsl}, {kPolicyName, "sslClient"}, {kResult, "1"}}}) ==
          TlsTrust::none);
    // What Safari writes for "always trust when connecting to 192.0.2.7".
    CHECK(word(Settings{{{kPolicy, kSsl},
                         {kPolicyString, "192.0.2.7"},
                         {kAllowedError, kExpired},
                         {kResult, "2"}}}) == TlsTrust::none);
    CHECK(word(Settings{{{kPolicy, kSsl}, {kApplication, "?"}, {kResult, "1"}}}) == TlsTrust::none);
    CHECK(word(Settings{{{kPolicy, kSsl}, {kKeyUsage, "1"}, {kResult, "1"}}}) == TlsTrust::none);
    CHECK(word(Settings{{{kPolicyString, "192.0.2.7"}}}) == TlsTrust::none);
}

TEST_CASE("ca: a denial wins wherever it stands", "[net][ca]") {
    CHECK(word(Settings{{{kResult, "3"}}}) == TlsTrust::denied);
    CHECK(word(Settings{{{kPolicy, kSsl}, {kResult, "3"}}}) == TlsTrust::denied);
    CHECK(word(Settings{{{kPolicy, kSsl}, {kResult, "1"}}, {{kResult, "3"}}}) == TlsTrust::denied);
    // Also one for a single host, or one lol cannot read the use of.
    CHECK(word(Settings{{{kPolicy, kSsl}, {kPolicyString, "one.example"}, {kResult, "3"}},
                        {{kPolicy, kSsl}, {kResult, "1"}}}) == TlsTrust::denied);
    CHECK(word(Settings{{{kPolicy, "?"}, {kResult, "3"}}, {{kPolicy, kSsl}, {kResult, "1"}}}) ==
          TlsTrust::denied);
    // For mail alone it says nothing about a server.
    CHECK(word(Settings{{{kPolicy, kSmime}, {kResult, "3"}}, {{kPolicy, kSsl}, {kResult, "1"}}}) ==
          TlsTrust::root);
    // Whoever says it: the user's holds against the administrator's trust, and the other way.
    const bool admin = GENERATE(true, false);
    const auto words = tls_trust(Records{
        {.certificate = "der", .admin = admin, .settings = Settings{{{kResult, "3"}}}},
        {.certificate = "der", .admin = !admin, .settings = Settings{}},
    });
    CHECK(words.at("der") == TlsTrust::denied);
}

TEST_CASE("ca: trust for TLS servers, or for every use, counts", "[net][ca]") {
    CHECK(word(Settings{}) == TlsTrust::root); // Apple: no settings at all is every use
    CHECK(word(Settings{{{kResult, "1"}}}) == TlsTrust::root);
    CHECK(word(Settings{{{kResult, "2"}}}) == TlsTrust::as_root);
    CHECK(word(Settings{{{kPolicy, kSsl}}}) == TlsTrust::root); // Apple: no result is TrustRoot
    // mkcert's.
    CHECK(word(Settings{{{kPolicy, kSsl}, {kPolicyName, "sslServer"}, {kResult, "1"}},
                        {{kPolicy, kBasic}, {kPolicyName, "basicX509"}, {kResult, "1"}}}) ==
          TlsTrust::root);
    // "Always Trust" in Keychain Access: an entry for each use and error. lol does not let the
    // error pass, and takes the trust.
    CHECK(word(Settings{{{kPolicy, kSmime}, {kAllowedError, kExpired}, {kResult, "1"}},
                        {{kPolicy, kSsl}, {kAllowedError, kExpired}, {kResult, "1"}},
                        {{kAllowedError, kExpired}, {kResult, "1"}}}) == TlsTrust::root);
    // Trust for one host beside trust for all takes nothing away.
    CHECK(word(Settings{{{kPolicy, kSsl}, {kPolicyString, "one.example"}, {kResult, "1"}},
                        {{kPolicy, kSsl}, {kResult, "1"}}}) == TlsTrust::root);
}

TEST_CASE("ca: the first trust setting that fits decides, as in macOS", "[net][ca]") {
    CHECK(word(Settings{{{kPolicy, kSsl}, {kResult, "4"}}, {{kResult, "1"}}}) == TlsTrust::none);
    CHECK(word(Settings{{{kPolicy, kSsl}, {kResult, "1"}}, {{kResult, "4"}}}) == TlsTrust::root);
    // "As usual" for one host: for that host the trust that follows does not hold.
    CHECK(word(Settings{{{kPolicy, kSsl}, {kPolicyString, "one.example"}, {kResult, "4"}},
                        {{kResult, "1"}}}) == TlsTrust::none);
}

TEST_CASE("ca: the administrator's trust settings stand before the user's", "[net][ca]") {
    const auto words = tls_trust(Records{
        {.certificate = "user", .admin = false, .settings = Settings{}},
        {.certificate = "both", .admin = false, .settings = Settings{}},
        {.certificate = "both", .admin = true, .settings = Settings{{{kPolicy, kSmime}}}},
        {.certificate = "admin", .admin = false, .settings = Settings{{{kPolicy, kSmime}}}},
        {.certificate = "admin", .admin = true, .settings = Settings{}},
        {.certificate = "unread", .admin = false, .settings = Settings{}},
        {.certificate = "unread", .admin = true, .settings = std::nullopt},
    });
    CHECK(words.at("user") == TlsTrust::root);
    CHECK(words.at("both") == TlsTrust::none);
    CHECK(words.at("admin") == TlsTrust::root);
    CHECK(words.at("unread") == TlsTrust::none);
    CHECK(tls_trust({}).empty());
}

// ---- what the client makes of them ----------------------------------------------------

TEST_CASE("client: who names what to trust gets only that, whatever the keychain says",
          "[net][client][tls][ca]") {
    const TempDir dir;
    const auto company = TestCa::generate();
    const auto other = TestCa::generate();
    const std::string file = other.write_ca(dir.path());
    const std::string how = GENERATE("SSL_CERT_FILE", "SSL_CERT_DIR", "ca_file");
    INFO(how);
    const ScopedEnv env{{"SSL_CERT_FILE", how == "SSL_CERT_FILE" ? file.c_str() : ""},
                        {"SSL_CERT_DIR", how == "SSL_CERT_DIR" ? dir.path().c_str() : ""}};
    const FakeServer server([](const Received&) { return ok(); }, &company);
    int asked = 0;
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = how == "ca_file" ? file : "",
                                     .trust_records = [&]() -> std::expected<Records, std::string> {
                                         ++asked;
                                         return Records{{.certificate = TestCa::der(company.ca_pem),
                                                         .admin = true,
                                                         .settings = Settings{}}};
                                     }});
    const auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::tls);
    CHECK(res.error().fix == "set SSL_CERT_FILE to the CA that signed it");
    CHECK(asked == 0);
    CHECK(server.requests().empty());
}

TEST_CASE("client: what the keychain does not trust for TLS is refused", "[net][client][tls][ca]") {
    const ScopedEnv env = nothing_named();
    // One of each for all cases: every one of them is named alike, and another run's are others.
    const auto company = TestCa::generate_with_middle();
    const auto stranger = TestCa::generate();
    const std::string root = TestCa::der(company.ca_pem);
    const std::string middle = TestCa::der(company.middle_pem);
    const std::string own = TestCa::der(company.leaf_pem);
    const Settings all{};
    const Settings denied{{{kResult, "3"}}};
    const Settings mail{{{kPolicy, kSmime}}};
    const Settings as_root{{{kResult, "2"}}};

    struct Case {
        std::string why;
        Records records;
        std::string refusal; // empty: it is served
    };

    const std::string unknown = "unable to get local issuer certificate";
    const std::string no = "a certificate in its chain is set to Never Trust in the keychain";
    const std::vector<Case> cases{
        // What the others are held against: with this they would all be served.
        {"the root is trusted", {{.certificate = root, .admin = true, .settings = all}}, ""},
        {"nothing is trusted", {}, unknown},
        {"another CA is",
         {{.certificate = TestCa::der(stranger.ca_pem), .admin = true, .settings = all}},
         "certificate signature failure"}, // it has the same name
        {"for mail only", {{.certificate = root, .admin = true, .settings = mail}}, unknown},
        {"it is denied", {{.certificate = root, .admin = true, .settings = denied}}, no},
        {"another CA of its name is",
         {{.certificate = TestCa::der(stranger.ca_pem), .admin = true, .settings = denied}},
         unknown},
        {"the CA between is denied",
         {{.certificate = root, .admin = true, .settings = all},
          {.certificate = middle, .admin = false, .settings = denied}},
         no},
        {"the server's own is denied",
         {{.certificate = root, .admin = true, .settings = all},
          {.certificate = own, .admin = false, .settings = denied}},
         no},
        {"a CA below the root is trusted as a root",
         {{.certificate = middle, .admin = true, .settings = all}},
         unknown},
        {"the root is trusted as if it were none",
         {{.certificate = root, .admin = true, .settings = as_root}},
         unknown},
        {"it is no certificate",
         {{.certificate = "not DER", .admin = true, .settings = all}},
         unknown},
    };
    const FakeServer server([](const Received&) { return ok(); }, &company);
    for (const auto& c : cases) {
        INFO(c.why);
        asio::io_context ioc;
        HttpsClient client(ClientOptions{
            .trust_records = [&] { return std::expected<Records, std::string>(c.records); }});
        const auto res = run(ioc, client.request({.url = server.url()}));
        CHECK(res.has_value() == c.refusal.empty());
        if (!res) {
            // Only what is denied stays so: whoever serves the rest may be gone in an hour.
            CHECK(res.error().code == (c.refusal == no ? Code::trust : Code::tls));
            CHECK(res.error().message ==
                  std::format("TLS certificate of 127.0.0.1 rejected: {}", c.refusal));
        }
    }
    CHECK(server.requests().size() == 1); // the first case's
}

TEST_CASE("client: the name of a server is checked whoever trusts its CA",
          "[net][client][tls][ca]") {
    const ScopedEnv env = nothing_named();
    const auto company = TestCa::generate("DNS:api.example.com");
    const FakeServer server([](const Received&) { return ok(); }, &company);
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.trust_records = [&] {
        return std::expected<Records, std::string>(Records{
            {.certificate = TestCa::der(company.ca_pem), .admin = true, .settings = Settings{}}});
    }});
    const auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::tls);
    CHECK(res.error().message.contains("mismatch"));
}

TEST_CASE("client: a keychain that cannot be read is said, with what to do",
          "[net][client][tls][ca]") {
    const ScopedEnv env = nothing_named();
    const auto company = TestCa::generate();
    const FakeServer server([](const Received&) { return ok(); }, &company);
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.trust_records = []() -> std::expected<Records, std::string> {
        return std::unexpected("trustd says no");
    }});
    const auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::tls);
    CHECK(res.error().message.contains("rejected: ")); // why the server was refused comes first
    CHECK(res.error().message.contains("trustd says no"));
    CHECK(res.error().fix.contains("SSL_CERT_FILE"));
}

TEST_CASE("client: a keychain that hangs holds up no other connection, and is asked once",
          "[net][client][tls][ca][concurrency]") {
    const ScopedEnv env = nothing_named();
    const TempDir dir;
    const auto listed = TestCa::generate();
    const auto company = TestCa::generate();
    const FakeServer known([](const Received&) { return ok(); }, &listed);
    const FakeServer behind([](const Received&) { return ok(); }, &company);
    const FakeServer behind_too([](const Received&) { return ok(); }, &company);
    HeldKeychain keychain(
        {{.certificate = TestCa::der(company.ca_pem), .admin = true, .settings = Settings{}}});
    asio::io_context ioc; // one thread runs it: what blocks that one blocks them all
    HttpsClient client(ClientOptions{.ca_dir = listed.write_hashed(dir.path()),
                                     .trust_records = keychain.reader(),
                                     .trust_wait = 10ms});
    std::optional<bool> first;
    std::optional<bool> second;
    std::optional<bool> meanwhile;
    asio::co_spawn(ioc, get(&client, behind.url(), &first), asio::detached);
    asio::co_spawn(ioc, get(&client, behind_too.url(), &second), asio::detached);
    asio::co_spawn(
        ioc,
        [](HttpsClient* c, HeldKeychain* held, std::string url, std::optional<bool>* served)
            -> asio::awaitable<void> {
            const bool asked = co_await is_asked(held);
            if (asked) {
                co_await get(c, std::move(url), served);
            }
            held->release();
        }(&client, &keychain, known.url(), &meanwhile),
        asio::detached);
    ioc.run();
    CHECK(meanwhile == true);
    CHECK_FALSE(keychain.gave_up()); // the other was served while the keychain still hung
    CHECK(first == true);
    CHECK(second == true);
    CHECK(keychain.asked() == 1);
}

TEST_CASE("client: a cancelled request does not wait for a keychain that hangs",
          "[net][client][tls][ca][concurrency]") {
    const ScopedEnv env = nothing_named();
    const TempDir dir;
    // It waits for what is trusted; or, the server being known, for what is denied.
    const bool known = GENERATE(false, true);
    INFO("the server is known: " << known);
    const auto company = TestCa::generate();
    const auto other = TestCa::generate();
    const FakeServer server([](const Received&) { return ok(); }, &company);
    const HeldKeychain keychain({});
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_dir = (known ? company : other).write_hashed(dir.path()),
                                     .trust_records = keychain.reader()});
    asio::cancellation_signal cancel;
    std::optional<Code> ended;
    asio::co_spawn(
        ioc,
        client.request({.url = server.url()}),
        asio::bind_cancellation_slot(cancel.slot(), [&](const std::exception_ptr& e, auto res) {
            if (!e && !res) {
                ended = res.error().code;
            }
        }));
    asio::co_spawn(
        ioc,
        [](const HeldKeychain* held, asio::cancellation_signal* signal) -> asio::awaitable<void> {
            const bool asked = co_await is_asked(held);
            if (asked) {
                signal->emit(asio::cancellation_type::terminal);
            }
        }(&keychain, &cancel),
        asio::detached);
    ioc.run();
    CHECK(ended == Code::cancelled);
    CHECK_FALSE(keychain.gave_up());
    CHECK(server.requests().empty());
}

TEST_CASE("client: a CA that is named and is not there is an error that says so",
          "[net][client][tls][ca]") {
    const TempDir dir;
    const auto ca = TestCa::generate();
    const std::string good = ca.write_hashed(dir.path());
    const std::string gone = (dir.path() / "gone").string();
    const std::string empty = (dir.path() / "empty.pem").string();
    std::ofstream(empty) << "no certificate\n";

    struct Case {
        std::string file;
        std::string dirs;
        std::string unread;
        std::string variable;
    };

    const auto c = GENERATE_COPY(Case{gone, "", gone, "SSL_CERT_FILE"},
                                 Case{gone, good, gone, "SSL_CERT_FILE"},
                                 Case{empty, "", empty, "SSL_CERT_FILE"},
                                 Case{"", gone, gone, "SSL_CERT_DIR"});
    INFO("SSL_CERT_FILE=" << c.file << " SSL_CERT_DIR=" << c.dirs);
    const ScopedEnv env{{"SSL_CERT_FILE", c.file.c_str()}, {"SSL_CERT_DIR", c.dirs.c_str()}};
    const FakeServer server([](const Received&) { return ok(); }, &ca);
    asio::io_context ioc;
    HttpsClient client;
    const auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::trust); // it is read once: no wait brings another answer
    INFO(res.error().message);
    CHECK(res.error().message.starts_with(
        std::format("cannot load CA certificates from '{}': ", c.unread)));
    CHECK(res.error().fix ==
          std::format("correct {}, or unset it for the system's certificates", c.variable));
    CHECK(client.stats().connects == 0);
}

TEST_CASE(
    "client: a server nobody vouches for may be gone later, also when a bundle cannot be read",
    "[net][client][tls][ca]") {
    const TempDir dir;
    const auto stranger = TestCa::generate();
    const FakeServer server([](const Received&) { return ok(); }, &stranger);
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = (dir.path() / "gone").string(),
                                     .ca_dir = TestCa::generate().write_hashed(dir.path())});
    const auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::tls); // the directory works: another server would be served
    CHECK(res.error().message.contains("rejected: "));
    CHECK(res.error().message.contains("cannot load CA certificates from"));
}

TEST_CASE("client: what the keychain denies is refused, also when the bundle vouches for it",
          "[net][client][tls][ca]") {
    const ScopedEnv env = nothing_named();
    const TempDir dir;
    const auto ca = TestCa::generate_with_middle();
    const auto stranger = TestCa::generate();
    const std::string hashed = ca.write_hashed(dir.path());
    TestCa with_more = ca; // the server sends one more, which no path to the root needs
    with_more.leaf_pem += stranger.ca_pem;
    TrustRecord for_mail = denial_of(ca.ca_pem);
    for_mail.settings = Settings{{{kPolicy, kSmime}, {kResult, "3"}}};

    struct Case {
        std::string what;
        TrustRecord record;
        bool served;
        const TestCa* shown;
    };

    const std::vector<Case> cases{
        {"another CA", denial_of(stranger.ca_pem), true, &ca},
        {"another CA, which the server sends", denial_of(stranger.ca_pem), false, &with_more},
        {"the root, for mail", for_mail, true, &with_more},
        {"the root", denial_of(ca.ca_pem), false, &ca},
        {"the CA between", denial_of(ca.middle_pem), false, &ca},
        {"the server's own", denial_of(ca.leaf_pem), false, &ca},
    };
    for (const auto& c : cases) {
        INFO("denied: " << c.what);
        const FakeServer server([](const Received&) { return ok(); }, c.shown);
        asio::io_context ioc;
        HttpsClient client(
            ClientOptions{.ca_dir = hashed, .trust_records = keychain_of({c.record})});
        for (unsigned n = 1; n <= 2; ++n) {
            const auto res = run(ioc, client.request({.url = server.url()}));
            CHECK(res.has_value() == c.served);
            if (!res) {
                CHECK(res.error().code == Code::trust);
                CHECK(res.error().message == kDenied);
                CHECK_FALSE(res.error().sent);
            }
            CHECK(client.stats().connects == n); // no other set is asked
        }
        CHECK(server.requests().size() == (c.served ? 2 : 0));
        CHECK(client.stats().tls_resumed == (c.served ? 1 : 0));
    }
}

TEST_CASE("client: a connection opened ahead waits for no keychain, and is looked at before use",
          "[net][client][tls][ca][concurrency]") {
    const ScopedEnv env = nothing_named();
    const TempDir dir;
    const auto ca = TestCa::generate();
    const FakeServer server([](const Received&) { return ok(); }, &ca);
    HeldKeychain keychain({denial_of(ca.leaf_pem)});
    asio::io_context ioc;
    HttpsClient client(
        ClientOptions{.ca_dir = ca.write_hashed(dir.path()), .trust_records = keychain.reader()});
    const auto warmed = run(ioc, client.warm(server.url()));
    REQUIRE(warmed.has_value());
    CHECK_FALSE(keychain.gave_up());
    keychain.release();
    const auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().message == kDenied);
    CHECK(client.stats().connects == 1);
    CHECK(server.requests().empty());
}

TEST_CASE("client: a denial that comes late holds for the pool and for new connections",
          "[net][client][tls][ca][concurrency]") {
    const ScopedEnv env = nothing_named();
    const TempDir dir;
    const auto ca = TestCa::generate();
    const FakeServer server([](const Received&) { return Script{Send{http_response(200, "ok")}}; },
                            &ca);
    HeldKeychain keychain({denial_of(ca.leaf_pem)});
    std::vector<std::string> warned;
    asio::io_context ioc;
    HttpsClient client(
        ClientOptions{.ca_dir = ca.write_hashed(dir.path()),
                      .trust_records = keychain.reader(),
                      .trust_wait = 10ms,
                      .denials_unseen = [&](const std::string& why) { warned.push_back(why); }});
    // The keychain hangs: that is no reason not to connect. It is said, and once.
    for (int i = 0; i < 2; ++i) {
        REQUIRE(run(ioc, client.request({.url = server.url()})).has_value());
    }
    CHECK_FALSE(keychain.gave_up());
    CHECK(client.stats().reused == 1);
    REQUIRE(warned.size() == 1);
    CHECK(warned.front() == "no answer in 10ms");

    keychain.release();
    std::string refusal;
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    while (refusal.empty() && std::chrono::steady_clock::now() < deadline) { // it is on its way
        const auto res = run(ioc, client.request({.url = server.url()}));
        if (!res) {
            refusal = res.error().message;
        }
    }
    CHECK(refusal == kDenied);
    CHECK(client.stats().connects == 1); // it was the connection of the pool that was refused
    const auto fresh = run(ioc, client.request({.url = server.url()}));
    REQUIRE_FALSE(fresh.has_value());
    CHECK(fresh.error().message == kDenied);
    CHECK(client.stats().connects == 2);
    CHECK(client.stats().tls_resumed == 0); // a resumed session shows no chain to look at
    CHECK(warned.size() == 1);
}

TEST_CASE("client: a keychain that cannot be read keeps lol from no server the bundle knows",
          "[net][client][tls][ca]") {
    const ScopedEnv env = nothing_named();
    const TempDir dir;
    const auto ca = TestCa::generate();
    const FakeServer server([](const Received&) { return ok(); }, &ca);
    std::vector<std::string> warned;
    asio::io_context ioc;
    HttpsClient client(
        ClientOptions{.ca_dir = ca.write_hashed(dir.path()),
                      .trust_records = []() -> std::expected<Records, std::string> {
                          return std::unexpected("trustd says no");
                      },
                      .denials_unseen = [&](const std::string& why) { warned.push_back(why); }});
    for (int i = 0; i < 2; ++i) {
        CHECK(run(ioc, client.request({.url = server.url()})).has_value());
    }
    CHECK(client.stats().tls_resumed == 1); // there will be no answer to wait for
    REQUIRE(warned.size() == 1);
    CHECK(warned.front() == "trustd says no");
}

TEST_CASE("client: a CA the keychain trusts for TLS is trusted, and asked for once",
          "[net][client][tls][ca]") {
    const ScopedEnv env = nothing_named();
    const bool deep = GENERATE(false, true); // the CA between, trusted as if it were a root
    INFO("the CA between: " << deep);
    const auto company = deep ? TestCa::generate_with_middle() : TestCa::generate();
    const FakeServer server([](const Received&) { return ok(); }, &company);
    int asked = 0;
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.trust_records = [&]() -> std::expected<Records, std::string> {
        ++asked;
        return Records{{.certificate = TestCa::der(deep ? company.middle_pem : company.ca_pem),
                        .admin = true,
                        .settings = Settings{{{kPolicy, kSsl}, {kResult, deep ? "2" : "1"}}}}};
    }});
    const auto first = run(ioc, client.request({.url = server.url()}));
    REQUIRE(first.has_value());
    const auto connects = client.stats().connects;
    CHECK(connects >= 2); // the machine's own certificates were asked before
    const auto second = run(ioc, client.request({.url = server.url()}));
    REQUIRE(second.has_value());
    CHECK(client.stats().connects == connects + 1); // the set that vouched goes first
    CHECK(asked == 1);
}

TEST_CASE("client: a server the directory knows is still served after the keychain vouched",
          "[net][client][tls][ca]") {
    const ScopedEnv env = nothing_named();
    const TempDir dir;
    const auto listed = TestCa::generate();
    const auto company = TestCa::generate();
    const FakeServer known([](const Received&) { return ok(); }, &listed);
    const FakeServer behind([](const Received&) { return ok(); }, &company);
    asio::io_context ioc;
    HttpsClient client(
        ClientOptions{.ca_dir = listed.write_hashed(dir.path()), .trust_records = [&] {
                          return std::expected<Records, std::string>(
                              Records{{.certificate = TestCa::der(company.ca_pem),
                                       .admin = false,
                                       .settings = Settings{}}});
                      }});
    for (const auto* server : {&behind, &known, &behind}) {
        const auto res = run(ioc, client.request({.url = server->url()}));
        INFO((res ? "" : res.error().message));
        CHECK(res.has_value());
    }
}

// With nothing made up: on a Mac this reads the settings of the machine it runs on.
TEST_CASE("client: a CA nobody trusts is refused, and the fix says what helps here",
          "[net][client][tls][ca]") {
    const ScopedEnv env = nothing_named();
    const auto stranger = TestCa::generate();
    const FakeServer server([](const Received&) { return ok(); }, &stranger);
    asio::io_context ioc;
    HttpsClient client;
    const auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::tls);
    CHECK(res.error().message.contains("rejected: "));
    CHECK_FALSE(res.error().message.contains("keychain")); // it could be read
    CHECK(res.error().fix ==
          std::format("set SSL_CERT_FILE to the CA that signed it{}", lol::os::kOrTrustTheCa));
}

// Failure first: "set SSL_CERT_FILE" for a certificate of another name, which cures nothing and
// leaves lol with that one CA for every host.
TEST_CASE("client: a trusted CA's certificate for another host has no CA to blame",
          "[net][client][tls][ca]") {
    const ScopedEnv env = nothing_named();
    const auto ca = TestCa::generate("DNS:elsewhere.example.com");
    const TempDir dir;
    const auto file = (dir.path() / "ca.pem").string();
    std::ofstream(file) << ca.ca_pem;
    const FakeServer server([](const Received&) { return ok(); }, &ca);
    asio::io_context ioc;
    HttpsClient client(ClientOptions{.ca_file = file, .trust_records = nullptr});
    const auto res = run(ioc, client.request({.url = server.url()}));
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error().code == Code::tls);
    CHECK(res.error().message.contains("mismatch"));
    CHECK(res.error().fix.empty());
}

// The one proof that a Mac says what the cases above make up. It changes the System keychain, so it
// runs only where the machine is thrown away afterwards: CI's.
TEST_CASE("client: the administrator of a Mac decides which CA counts",
          "[net][client][tls][ca][macos]") {
#if defined(__APPLE__)
    if (std::getenv("LOL_TEST_KEYCHAIN") == nullptr) {
        SKIP("it changes the System keychain: LOL_TEST_KEYCHAIN=1 on a machine to throw away");
    }
    const ScopedEnv env = nothing_named();

    struct Case {
        std::string how;
        bool trusted;
        std::string name{}; // a keychain takes no two of one name
        TestCa company{};
    };

    std::vector<Case> cases{
        {.how = "-r trustRoot", .trusted = true},
        {.how = "-r trustRoot -p ssl", .trusted = true},
        {.how = "-r trustRoot -p ssl -e certExpired", .trusted = true},
        {.how = "-r trustRoot -p smime", .trusted = false},
        {.how = "-r trustRoot -p ssl -s other.example", .trusted = false},
        {.how = "-r deny", .trusted = false},
        {.how = "-r deny -p ssl", .trusted = false},
    };
    static constexpr std::string_view kKeychain = "/Library/Keychains/System.keychain";
    // For what macOS wants an administrator at the screen it waits for one: hence the alarm.
    const auto security = [](const std::string& arguments) {
        const auto line = "sudo -n perl -e 'alarm 20; exec @ARGV' security " + arguments;
        return std::system(line.c_str()) == 0;
    };

    struct Restore {
        const decltype(security)& run;
        const std::vector<Case>& cases;

        ~Restore() {
            for (const auto& c : cases) {
                run(std::format("delete-certificate -c '{}' {}", c.name, kKeychain));
            }
        }
    };

    const TempDir dir;
    const Restore restore{security, cases};
    // All of them before anything else: to add one more, macOS 15 asks nobody, but to take one's
    // trust away it does. With the certificate deleted, its trust is gone unasked.
    for (std::size_t i = 0; i < cases.size(); ++i) {
        auto& c = cases[i];
        INFO(c.how);
        c.name = std::format("lol test CA {}", i + 1);
        c.company = TestCa::generate("DNS:localhost,IP:127.0.0.1", c.name.c_str());
        const auto pem = c.company.write_ca(dir.path(), std::format("{}.pem", i + 1));
        REQUIRE(security(std::format("add-trusted-cert -d {} -k {} '{}'", c.how, kKeychain, pem)));
    }
    for (const auto& c : cases) {
        INFO(c.how);
        const FakeServer server([](const Received&) { return ok(); }, &c.company);
        asio::io_context ioc;
        HttpsClient client;
        const auto res = run(ioc, client.request({.url = server.url()}));
        INFO((res ? "" : res.error().message));
        CHECK(res.has_value() == c.trusted);
        // And where the certificate directory vouches: only a denial counts against that.
        HttpsClient vouched(ClientOptions{.ca_dir = c.company.write_hashed(dir.path())});
        const auto known = run(ioc, vouched.request({.url = server.url()}));
        INFO((known ? "" : known.error().message));
        CHECK(known.has_value() == !c.how.contains("deny"));
        CHECK((known || known.error().message == kDenied));
    }
#else
    SKIP("only macOS has a keychain");
#endif
}
