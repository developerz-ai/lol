#pragma once

// A fake Chrome for web {look}: a shell script that, like Chrome with --remote-debugging-pipe,
// takes DevTools calls on fd 3 and answers on fd 4 until it is killed (so a test can prove its tree
// is). It passes both through named pipes to an in-process DevTools server that answers the calls
// look makes with a page's worth of events.

#include "lol/tools/web/limiter.hpp"

#include "support/temp_dir.hpp"
#include <fcntl.h>
#include <sys/stat.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/write.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace lol::test {

// What the fake browser does (outside the class: GCC cannot default a nested struct
// with member initializers as an argument of the class it sits in).
struct FakeDevToolsOptions {
    bool answer_navigate = true; // false: the page never loads
    std::function<void()> on_navigate{};
    std::chrono::milliseconds load_delay{0}; // per page, the pages of several tabs at once
    bool answer_close = true; // false: Target.closeTarget is never answered (a browser that stalls)
    std::string
        redirect_to{}; // set: app.js's request redirects there (same request id) before it fails
    // Set: this long after the load event the page gets its data, and only then is it `html`; until
    // then its body is empty. Its request is under way all that time, or with `silent` comes last.
    std::chrono::milliseconds data_after{0};
    bool silent = false;
    int status = 0; // set: the page itself answers with it
    std::string html = "<html><head><title>Shop</title></head><body><main><p>the page as "
                       "the browser rendered it</p></main></body></html>";
};

class FakeDevTools {
public:
    using Options = FakeDevToolsOptions;

    explicit FakeDevTools(Options options = {})
        : options_(std::move(options))
        , calls_in_(ioc_, open_fifo(dir_ / "calls"))
        , answers_(ioc_, open_fifo(dir_ / "answers")) {
        boost::asio::co_spawn(ioc_, session(), boost::asio::detached);
        thread_ = std::thread([this] { ioc_.run(); });
    }

    FakeDevTools(const FakeDevTools&) = delete;
    FakeDevTools& operator=(const FakeDevTools&) = delete;
    FakeDevTools(FakeDevTools&&) = delete;
    FakeDevTools& operator=(FakeDevTools&&) = delete;

    // Ends every coroutine on the server's own thread (both pipes closed, so their reads and writes
    // fail and they return), then joins.
    ~FakeDevTools() {
        boost::asio::post(ioc_, [this] {
            boost::system::error_code ignored; // closing what may already be closed
            calls_in_.close(ignored);
            answers_.close(ignored);
        });
        thread_.join();
    }

    // The shell line that passes DevTools through until it is killed.
    [[nodiscard]] std::string pass_through() const {
        return std::format("/bin/cat <&3 >'{}' &\nexec /bin/cat '{}' >&4", // PATH may be a test's
                           (dir_ / "calls").string(),
                           (dir_ / "answers").string());
    }

    // Every call received, as sent (method and params).
    [[nodiscard]] std::vector<boost::json::object> calls() const {
        const std::scoped_lock lock(mutex_);
        return calls_;
    }

    // A browser executable in `dir` that writes its argv to dir/argv, and to dir/env which of two
    // variables it was given (the names alone), then passes DevTools through; `exit_now` prints a
    // complaint and exits instead.
    [[nodiscard]] std::filesystem::path browser(const std::filesystem::path& dir,
                                                const std::string& name = "chromium",
                                                bool exit_now = false) const {
        const auto path = dir / name;
        std::ofstream f(path);
        f << "#!/bin/sh\n";
        f << "for a in \"$@\"; do printf '%s\\n' \"$a\"; done > '" << (dir / "argv").string()
          << "'\n";
        f << "echo \"${TEST_PLAIN+TEST_PLAIN} ${TEST_PROVIDER_KEY+TEST_PROVIDER_KEY}\" > '"
          << (dir / "env").string() << "'\n";
        if (exit_now) {
            f << "echo 'cannot open display' >&2\nexit 1\n";
        } else {
            f << pass_through() << "\n";
        }
        f.close();
        ::chmod(path.c_str(), 0700);
        return path;
    }

private:
    // Open for both directions, so opening never waits and a browser that goes is no end of file:
    // the next one finds it as it was.
    static int open_fifo(const std::filesystem::path& path) {
        const int fd =
            ::mkfifo(path.c_str(), 0600) == 0 ? ::open(path.c_str(), O_RDWR | O_CLOEXEC) : -1;
        if (fd < 0) {
            throw std::runtime_error("cannot make " + path.string());
        }
        return fd;
    }

    static constexpr auto kTuple = boost::asio::as_tuple(boost::asio::use_awaitable);

    static boost::json::object reply(const boost::json::object& call, boost::json::object result) {
        return {{"id", call.at("id")}, {"result", std::move(result)}};
    }

    static boost::json::object
    event(std::string_view method, boost::json::object params, std::string_view sid) {
        return {{"method", method}, {"params", std::move(params)}, {"sessionId", sid}};
    }

    // One write at a time: a page's events and another tab's replies interleave. False once the
    // server is going away.
    boost::asio::awaitable<bool> send(const boost::json::object& msg) {
        auto text = boost::json::serialize(msg);
        text.push_back('\0');
        const auto permit = co_await writing_.take();
        auto awaited =
            co_await boost::asio::async_write(answers_, boost::asio::buffer(text), kTuple);
        auto& [ec, n] = awaited;
        co_return !ec;
    }

    // A page's load: its events after load_delay, as a page of its own tab.
    boost::asio::awaitable<void> load(std::string url, std::string sid) {
        if (options_.load_delay.count() > 0) {
            boost::asio::steady_timer t(ioc_, options_.load_delay);
            (void)co_await t.async_wait(kTuple);
        }
        std::vector<boost::json::object> events{
            event("Network.requestWillBeSent",
                  {{"requestId", "r1"}, {"request", {{"url", url + "app.js"}}}},
                  sid),
            event("Network.loadingFailed",
                  {{"requestId", "r1"}, {"errorText", "net::ERR_CONNECTION_REFUSED"}},
                  sid),
            event("Network.responseReceived",
                  {{"response", {{"status", 404}, {"url", url + "a.css"}}}},
                  sid),
            event("Runtime.consoleAPICalled",
                  {{"type", "error"},
                   {"args", boost::json::array{{{"type", "string"}, {"value", "cart failed"}}}}},
                  sid),
            event("Runtime.exceptionThrown",
                  {{"exceptionDetails",
                    {{"text", "Uncaught"},
                     {"exception", {{"description", "TypeError: total is undefined"}}}}}},
                  sid),
            event("Page.loadEventFired", {{"timestamp", 1.0}}, sid)};
        if (options_.status != 0) { // the main frame has its tab's id
            events.insert(events.begin(),
                          event("Network.responseReceived",
                                {{"type", "Document"},
                                 {"frameId", "T" + sid.substr(1)},
                                 {"response", {{"status", options_.status}, {"url", url}}}},
                                sid));
        }
        if (!options_.redirect_to.empty()) {
            events.insert(events.begin() + 1,
                          event("Network.requestWillBeSent",
                                {{"requestId", "r1"},
                                 {"request", {{"url", options_.redirect_to}}},
                                 {"redirectResponse", {{"status", 302}}}},
                                sid));
        }
        const auto asks = event("Network.requestWillBeSent",
                                {{"requestId", "r2"}, {"request", {{"url", url + "api"}}}},
                                sid);
        if (options_.data_after.count() > 0 && !options_.silent) {
            events.push_back(asks);
        }
        for (const auto& e : events) {
            if (!co_await send(e)) {
                co_return;
            }
        }
        if (options_.data_after.count() > 0) {
            boost::asio::steady_timer t(ioc_, options_.data_after);
            (void)co_await t.async_wait(kTuple);
            {
                const std::scoped_lock lock(mutex_);
                built_.insert(sid);
            }
            if (options_.silent) {
                (void)co_await send(asks);
            }
            (void)co_await send(event("Network.loadingFinished", {{"requestId", "r2"}}, sid));
        }
    }

    [[nodiscard]] bool built(const std::string& sid) const {
        const std::scoped_lock lock(mutex_);
        return options_.data_after.count() == 0 || built_.contains(sid);
    }

    static boost::json::array ax_nodes() {
        return boost::json::parse(R"([
            {"nodeId":"1","ignored":false,"role":{"value":"RootWebArea"},"name":{"value":"Shop"},"childIds":["2","3","6"]},
            {"nodeId":"2","parentId":"1","ignored":false,"role":{"value":"heading"},"name":{"value":"Cart"},
             "properties":[{"name":"level","value":{"type":"integer","value":1}}],"childIds":["7"]},
            {"nodeId":"7","parentId":"2","ignored":false,"role":{"value":"StaticText"},"name":{"value":"Cart"}},
            {"nodeId":"3","parentId":"1","ignored":false,"role":{"value":"generic"},"childIds":["4","5"]},
            {"nodeId":"4","parentId":"3","ignored":false,"role":{"value":"button"},"name":{"value":"Pay"}},
            {"nodeId":"5","parentId":"3","ignored":true,"role":{"value":"generic"},"childIds":["8"]},
            {"nodeId":"8","parentId":"5","ignored":false,"role":{"value":"textbox"},"name":{"value":"Email"},"value":{"value":"a@b.c"}},
            {"nodeId":"6","parentId":"1","ignored":false,"role":{"value":"StaticText"},"name":{"value":"Total: 3 items"}}
        ])")
            .as_array();
    }

    boost::asio::awaitable<void> session() {
        std::string buf;
        for (;;) {
            auto awaited = co_await boost::asio::async_read_until(
                calls_in_, boost::asio::dynamic_buffer(buf), '\0', kTuple);
            auto& [ec, n] = awaited;
            if (ec) {
                co_return; // the server is going away
            }
            auto call = boost::json::parse(std::string_view(buf).substr(0, n - 1)).as_object();
            buf.erase(0, n);
            {
                const std::scoped_lock lock(mutex_);
                calls_.push_back(call);
            }
            const std::string method(call.at("method").as_string());
            const auto sid = call.contains("sessionId")
                                 ? std::string(call.at("sessionId").as_string())
                                 : std::string();
            if (method == "Target.createTarget") {
                if (!co_await send(reply(call, {{"targetId", std::format("T{}", ++tabs_)}}))) {
                    co_return;
                }
            } else if (method == "Target.attachToTarget") {
                const std::string target(call.at("params").at("targetId").as_string());
                if (!co_await send(reply(call, {{"sessionId", "S" + target.substr(1)}}))) {
                    co_return;
                }
            } else if (method == "Page.navigate") {
                if (options_.on_navigate) {
                    options_.on_navigate();
                }
                if (!options_.answer_navigate) {
                    continue;
                }
                const std::string url(call.at("params").at("url").as_string());
                {
                    const std::scoped_lock lock(mutex_);
                    urls_[sid] = url;
                }
                if (!co_await send(reply(call, {{"frameId", "F" + sid}}))) {
                    co_return;
                }
                boost::asio::co_spawn(ioc_, load(url, sid), boost::asio::detached);
            } else if (method == "Runtime.evaluate") {
                const auto expr = call.at("params").at("expression").as_string();
                std::string value;
                if (expr == "document.title") {
                    value = "Shop";
                } else if (expr == "location.href") {
                    const std::scoped_lock lock(mutex_);
                    value = urls_[sid] + "cart";
                } else if (expr == "document.documentElement.outerHTML") {
                    value = built(sid) ? options_.html : "<html></html>";
                } else { // the length of its text
                    value = built(sid) ? "1000" : "0";
                }
                if (!co_await send(
                        reply(call, {{"result", {{"type", "string"}, {"value", value}}}}))) {
                    co_return;
                }
            } else if (method == "Accessibility.getFullAXTree") {
                if (!co_await send(reply(call, {{"nodes", ax_nodes()}}))) {
                    co_return;
                }
            } else if (method == "Page.captureScreenshot") {
                if (!co_await send(reply(call, {{"data", "iVBORw0KGgo="}}))) {
                    co_return;
                }
            } else if (method == "Target.closeTarget" && !options_.answer_close) {
                continue;
            } else {
                if (!co_await send(reply(call, {}))) {
                    co_return;
                }
            }
        }
    }

    Options options_;
    TempDir dir_;
    boost::asio::io_context ioc_;
    boost::asio::posix::stream_descriptor calls_in_;
    boost::asio::posix::stream_descriptor answers_;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::vector<boost::json::object> calls_;
    std::map<std::string, std::string> urls_; // session → the URL its tab navigated to
    std::set<std::string> built_;             // sessions whose page has its data
    int tabs_ = 0;
    lol::tools::web::Semaphore writing_{1};
};

} // namespace lol::test
