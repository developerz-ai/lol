#pragma once

// A fake Chrome for web {look}: a shell script that says where DevTools listens, as Chrome does on
// stderr, then sleeps (so a test can prove its tree is killed), and an in-process DevTools server
// on 127.0.0.1:0 that answers the calls look makes with a page's worth of events.

#include "lol/tools/web/limiter.hpp"

#include "support/temp_dir.hpp"
#include <sys/stat.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/websocket/stream.hpp>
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
    std::string html = "<html><head><title>Shop</title></head><body><main><p>the page as "
                       "the browser rendered it</p></main></body></html>";
};

class FakeDevTools {
public:
    using Options = FakeDevToolsOptions;

    explicit FakeDevTools(Options options = {})
        : options_(std::move(options))
        , acceptor_(ioc_,
                    boost::asio::ip::tcp::endpoint(boost::asio::ip::make_address("127.0.0.1"), 0)) {
        boost::asio::co_spawn(ioc_, serve(), boost::asio::detached);
        thread_ = std::thread([this] { ioc_.run(); });
    }

    FakeDevTools(const FakeDevTools&) = delete;
    FakeDevTools& operator=(const FakeDevTools&) = delete;
    FakeDevTools(FakeDevTools&&) = delete;
    FakeDevTools& operator=(FakeDevTools&&) = delete;

    // Ends every coroutine on the server's own thread (the acceptor and the open connection
    // closed, so their reads fail and they return), then joins: a coroutine frame left for
    // ~io_context to destroy would close its socket after the reactor is gone.
    ~FakeDevTools() {
        boost::asio::post(ioc_, [this] {
            boost::system::error_code ignored; // closing what may already be closed
            acceptor_.close(ignored);
            if (current_) {
                boost::beast::get_lowest_layer(*current_).close(ignored);
            }
        });
        thread_.join();
    }

    [[nodiscard]] std::string ws_url() const {
        return "ws://127.0.0.1:" + std::to_string(acceptor_.local_endpoint().port()) +
               "/devtools/browser/fake";
    }

    // Every call received, as sent (method and params).
    [[nodiscard]] std::vector<boost::json::object> calls() const {
        const std::scoped_lock lock(mutex_);
        return calls_;
    }

    // A browser executable in `dir` that prints where this server listens, writes its argv to
    // dir/argv, then sleeps; `exit_now` prints a complaint and exits instead.
    [[nodiscard]] std::filesystem::path browser(const std::filesystem::path& dir,
                                                const std::string& name = "chromium",
                                                bool exit_now = false) const {
        const auto path = dir / name;
        std::ofstream f(path);
        f << "#!/bin/sh\n";
        f << "for a in \"$@\"; do printf '%s\\n' \"$a\"; done > '" << (dir / "argv").string()
          << "'\n";
        if (exit_now) {
            f << "echo 'cannot open display' >&2\nexit 1\n";
        } else {
            f << "echo 'DevTools listening on " << ws_url() << "' >&2\n";
            f << "exec /bin/sleep 600\n";
        }
        f.close();
        ::chmod(path.c_str(), 0700);
        return path;
    }

private:
    using Ws = boost::beast::websocket::stream<boost::asio::ip::tcp::socket>;
    static constexpr auto kTuple = boost::asio::as_tuple(boost::asio::use_awaitable);

    static boost::json::object reply(const boost::json::object& call, boost::json::object result) {
        return {{"id", call.at("id")}, {"result", std::move(result)}};
    }

    static boost::json::object
    event(std::string_view method, boost::json::object params, std::string_view sid) {
        return {{"method", method}, {"params", std::move(params)}, {"sessionId", sid}};
    }

    // One write at a time: a page's events and another tab's replies interleave. False once the
    // client hung up.
    boost::asio::awaitable<bool> send(Ws& ws, const boost::json::object& msg) {
        const auto text = boost::json::serialize(msg);
        const auto permit = co_await writing_.take();
        auto [ec, n] = co_await ws.async_write(boost::asio::buffer(text), kTuple);
        co_return !ec;
    }

    // A page's load: its events after load_delay, as a page of its own tab.
    boost::asio::awaitable<void>
    load(std::shared_ptr<Ws> shared, std::string url, std::string sid) {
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
        if (!options_.redirect_to.empty()) {
            events.insert(events.begin() + 1,
                          event("Network.requestWillBeSent",
                                {{"requestId", "r1"},
                                 {"request", {{"url", options_.redirect_to}}},
                                 {"redirectResponse", {{"status", 302}}}},
                                sid));
        }
        for (const auto& e : events) {
            if (!co_await send(*shared, e)) {
                co_return; // the client hung up mid-load
            }
        }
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

    boost::asio::awaitable<void> serve() {
        for (;;) {
            auto [aec, socket] = co_await acceptor_.async_accept(kTuple);
            if (aec) {
                co_return; // the server is going away
            }
            auto ws = std::make_shared<Ws>(std::move(socket));
            current_ = ws;
            if (auto [hec] = co_await ws->async_accept(kTuple); !hec) {
                co_await session(ws); // until the client hangs up; then the next one
            }
            current_.reset();
        }
    }

    boost::asio::awaitable<void> session(const std::shared_ptr<Ws>& shared) {
        Ws& ws = *shared;
        boost::beast::flat_buffer buf;
        for (;;) {
            buf.clear();
            if (auto [ec, n] = co_await ws.async_read(buf, kTuple); ec) {
                co_return;
            }
            auto call = boost::json::parse(boost::beast::buffers_to_string(buf.data())).as_object();
            {
                const std::scoped_lock lock(mutex_);
                calls_.push_back(call);
            }
            const std::string method(call.at("method").as_string());
            const auto sid = call.contains("sessionId")
                                 ? std::string(call.at("sessionId").as_string())
                                 : std::string();
            if (method == "Target.createTarget") {
                if (!co_await send(ws, reply(call, {{"targetId", std::format("T{}", ++tabs_)}}))) {
                    co_return;
                }
            } else if (method == "Target.attachToTarget") {
                const std::string target(call.at("params").at("targetId").as_string());
                if (!co_await send(ws, reply(call, {{"sessionId", "S" + target.substr(1)}}))) {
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
                if (!co_await send(ws, reply(call, {{"frameId", "F" + sid}}))) {
                    co_return;
                }
                boost::asio::co_spawn(ioc_, load(shared, url, sid), boost::asio::detached);
            } else if (method == "Runtime.evaluate") {
                const auto expr = call.at("params").at("expression").as_string();
                std::string value;
                if (expr == "document.title") {
                    value = "Shop";
                } else if (expr == "location.href") {
                    const std::scoped_lock lock(mutex_);
                    value = urls_[sid] + "cart";
                } else {
                    value = options_.html;
                }
                if (!co_await send(
                        ws, reply(call, {{"result", {{"type", "string"}, {"value", value}}}}))) {
                    co_return;
                }
            } else if (method == "Accessibility.getFullAXTree") {
                if (!co_await send(ws, reply(call, {{"nodes", ax_nodes()}}))) {
                    co_return;
                }
            } else if (method == "Page.captureScreenshot") {
                if (!co_await send(ws, reply(call, {{"data", "iVBORw0KGgo="}}))) {
                    co_return;
                }
            } else if (method == "Target.closeTarget" && !options_.answer_close) {
                continue;
            } else {
                if (!co_await send(ws, reply(call, {}))) {
                    co_return;
                }
            }
        }
    }

    Options options_;
    boost::asio::io_context ioc_;
    boost::asio::ip::tcp::acceptor acceptor_;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::vector<boost::json::object> calls_;
    std::map<std::string, std::string> urls_; // session → the URL its tab navigated to
    int tabs_ = 0;
    std::shared_ptr<Ws> current_; // the open connection, on the server's thread only
    lol::tools::web::Semaphore writing_{1};
};

} // namespace lol::test
