// The harness's own contract: a fake provider that keeps a closed connection open would make a
// client waiting for EOF hang until teardown.
#include "lol/os/fd.hpp"

#include "support/child.hpp"
#include "support/fake_provider.hpp"
#include "support/repl.hpp"
#include "support/requests.hpp"
#include "support/temp_dir.hpp"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace lol::e2e;

namespace {

// Connected TCP socket to 127.0.0.1:port; closed on destruction.
class Conn {
public:
    explicit Conn(std::uint16_t port) : fd_(::socket(AF_INET, SOCK_STREAM, 0)) {
        REQUIRE(fd_);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        // sockaddr_in → sockaddr is the documented BSD sockets idiom.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        REQUIRE(::connect(fd_.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == 0);
    }

    void send(std::string_view bytes) const {
        REQUIRE(::send(fd_.get(), bytes.data(), bytes.size(), MSG_NOSIGNAL) ==
                static_cast<ssize_t>(bytes.size()));
    }

    // Everything until EOF; false when no EOF came within `timeout`.
    bool read_to_eof(std::string& out, std::chrono::milliseconds timeout) const {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        std::array<char, 4096> buf{};
        for (;;) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now());
            if (left.count() <= 0) {
                return false;
            }
            pollfd p{.fd = fd_.get(), .events = POLLIN, .revents = 0};
            if (::poll(&p, 1, static_cast<int>(left.count())) <= 0) {
                return false;
            }
            const auto n = ::recv(fd_.get(), buf.data(), buf.size(), 0);
            if (n <= 0) {
                return n == 0;
            }
            out.append(buf.data(), static_cast<std::size_t>(n));
        }
    }

private:
    lol::os::Fd fd_;
};

} // namespace

TEST_CASE("e2e: the fake provider closes a Connection: close socket after answering", "[e2e]") {
    auto provider = FakeProvider::start([](const HttpRequest&) {
        return HttpResponse{.status = 200, .content_type = "text/plain", .body = "hi"};
    });
    REQUIRE(provider.has_value());
    const Conn conn((*provider)->port());
    conn.send("GET /v1/models HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
    std::string response;
    CHECK(conn.read_to_eof(response, std::chrono::seconds{20}));
    CHECK(response.starts_with("HTTP/1.1 200"));
    CHECK(response.ends_with("\r\n\r\nhi"));
    CHECK(response.contains("Connection: close"));
}

TEST_CASE("e2e: the fake provider keeps a keep-alive socket for the next request", "[e2e]") {
    auto provider = FakeProvider::start([](const HttpRequest&) {
        return HttpResponse{.status = 200, .content_type = "text/plain", .body = "hi"};
    });
    REQUIRE(provider.has_value());
    const Conn conn((*provider)->port());
    conn.send("GET /a HTTP/1.1\r\nHost: x\r\n\r\nGET /b HTTP/1.1\r\nHost: x\r\nConnection: "
              "close\r\n\r\n");
    std::string response;
    CHECK(conn.read_to_eof(response, std::chrono::seconds{20}));
    REQUIRE((*provider)->requests().size() == 2);
    CHECK((*provider)->requests()[1].target == "/b");
}

TEST_CASE("e2e: a child never stands still because its test waits for something else", "[e2e]") {
    const bool pty = GENERATE(true, false);
    INFO(pty);
    const TempDir dir{"unread"};
    const Gate gate{dir.path(), "wrote"};
    // More than any terminal or pipe takes: a Mac's terminal is full after a kilobyte or two.
    constexpr std::string_view kMuch = "head -c 2000000 /dev/zero | tr '\\0' x; ";
    auto child = Child::spawn(
        {.argv = {"/bin/sh", "-c", std::format("{0} {{ {0} }} >&2; {1}", kMuch, gate.command())},
         .cwd = dir.path(),
         .env = inherited_env(),
         .stdin_data = {},
         .pty = pty});
    REQUIRE(child.has_value());
    REQUIRE(
        within(std::chrono::seconds{20}, [&] { return std::filesystem::exists(gate.reached()); }));
    gate.open();
    const auto exit = child->wait(std::chrono::seconds{20});
    REQUIRE(exit.has_value());
    CHECK(exit.value_or(Exit{}).code == 0);
    CHECK(child->out().size() + child->err().size() == 4'000'000); // and all of it is kept
}

TEST_CASE("e2e: the REPL fixture waits for the editor's mode, not for a second prompt", "[e2e]") {
    Repl repl{ScriptedModel{"claude-e2e-1"}};
    const auto exe = repl.world().own_binary();
    const Gate mode{repl.root().parent_path(), "mode"};
    // own_binary is a hard link: replace it, never truncate the real lol binary.
    REQUIRE(std::filesystem::remove(exe));
    {
        std::ofstream program{exe};
        // Hold the mode switch after the only prompt until the test releases it.
        program << "#!/bin/sh\n"
                   "saved=$(stty -g) || exit 1\n"
                   "printf '❯ '\n"
                << mode.command()
                << "\n"
                   "stty raw -echo -iexten icrnl || exit 1\n"
                   "IFS= read -r line || exit 1\n"
                   "printf 'accepted:%s\\n' \"$line\"\n"
                   "stty \"$saved\"\n";
        program.close();
        REQUIRE(program.good());
    }
    std::filesystem::permissions(exe, std::filesystem::perms::owner_all);

    std::atomic<bool> started{false};
    bool reached = false;
    bool blocked = false;
    bool opened = false;
    // Only the main thread touches the REPL and Catch assertions. Always release the gate,
    // including when start returns too early, so a failed check cannot strand the child.
    std::jthread release_mode{[&] {
        reached = within(std::chrono::seconds{20},
                         [&] { return std::filesystem::exists(mode.reached()); });
        if (reached) {
            blocked = !within(std::chrono::seconds{1}, [&] { return started.load(); });
            opened = release_fifo(repl.root().parent_path() / "mode.open");
        }
    }};
    repl.start(); // no key or redraw can produce a second prompt
    started.store(true);
    release_mode.join();
    REQUIRE(reached);
    REQUIRE(opened);
    CHECK(blocked); // before type(), whose own raw-mode wait must not mask a broken start()
    repl.type("READY");
    REQUIRE(repl.shows("accepted:READY"));
    CHECK(repl.left()); // the process ended and restored the terminal
    REQUIRE(repl.out().contains("❯"));
    CHECK(repl.out().find("❯") == repl.out().rfind("❯"));
}

TEST_CASE("e2e: a test can tell when a child has read its keys", "[e2e]") {
    const TempDir dir{"keys"};
    const Gate gate{dir.path(), "read"};
    auto child = Child::spawn(
        {.argv = {"/bin/sh",
                  "-c",
                  "stty raw -echo; " + gate.command("dd bs=4 count=1; echo took; read -r more")},
         .cwd = dir.path(),
         .env = inherited_env(),
         .stdin_data = {},
         .pty = true});
    REQUIRE(child.has_value());
    REQUIRE(child->read_until(std::chrono::seconds{60},
                              [&] { return std::filesystem::exists(gate.reached()); }));
    CHECK(child->input_read()); // nothing was typed
    REQUIRE(child->write("abcd"));
    CHECK_FALSE(child->input_read()); // at once, while the kernel still hands them over
    gate.open();
    REQUIRE(child->wait_for_output("took", std::chrono::seconds{60}));
    CHECK(child->input_read());
}

TEST_CASE("e2e: sent_tool_result finds the result lol sent for one call, and only that one",
          "[e2e]") {
    const std::vector<HttpRequest> requests{
        {.method = "POST", .target = "/v1/messages", .headers = {}, .body = "not json"},
        {.method = "POST",
         .target = "/v1/messages",
         .headers = {},
         .body = R"({"messages":[{"role":"user","content":[{"type":"tool_result",)"
                 R"("tool_use_id":"t0","is_error":true,"content":[{"type":"text","text":"a"},)"
                 R"({"type":"text","text":"b"}]}]}]})"},
    };
    CHECK_FALSE(sent_tool_result(requests, "t1").has_value());
    const auto found = sent_tool_result(requests, "t0");
    REQUIRE(found.has_value());
    // A sentinel that fails every check below, so the value is read without an unchecked access.
    const auto sent = found.value_or(SentToolResult{.request = 99, .is_error = false, .text = {}});
    CHECK(sent.request == 1);
    CHECK(sent.is_error);
    CHECK(sent.text == "ab");
}
