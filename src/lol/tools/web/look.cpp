#include "lol/tools/web/look.hpp"

#include "lol/tools/fs.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"

#include <openssl/evp.h>
#include <unistd.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/readable_pipe.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/websocket/stream.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <mutex>
#include <optional>
#include <ranges>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <variant>

namespace lol::tools::web {

namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace json = boost::json;
using Ws = beast::websocket::stream<beast::tcp_stream>;

constexpr std::size_t kMaxListed = 20;          // console errors, failed requests
constexpr std::size_t kMaxLine = 300;           // each of them
constexpr std::size_t kMaxName = 120;           // a name in the outline
constexpr std::size_t kMaxBanner = 64UZ * 1024; // browser output before it says where it listens
constexpr std::size_t kMaxTracked = 4096;       // request ids remembered for their URL
constexpr std::size_t kMaxMessage = 64UZ * 1024 * 1024; // a screenshot or a large tree
constexpr std::chrono::milliseconds kSettle{500};       // after load: late scripts and their errors
constexpr std::chrono::milliseconds kGrace{500};
constexpr std::string_view kListening = "DevTools listening on ";

std::string cut(std::string_view s, std::size_t max) {
    std::string out;
    for (const char c : s.substr(0, max)) {
        out += c == '\n' || c == '\r' || c == '\t' ? ' ' : c;
    }
    if (s.size() > max) {
        while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0U) == 0x80U) {
            out.pop_back(); // never half a character
        }
        if (!out.empty() && (static_cast<unsigned char>(out.back()) & 0x80U) != 0) {
            out.pop_back();
        }
        out += "…";
    }
    return out;
}

std::string_view str_at(const json::object& o, std::string_view key) {
    if (const auto* v = o.if_contains(key); v != nullptr && v->is_string()) {
        return v->get_string();
    }
    return {};
}

const json::object* obj_at(const json::object& o, std::string_view key) {
    if (const auto* v = o.if_contains(key); v != nullptr && v->is_object()) {
        return &v->get_object();
    }
    return nullptr;
}

// The profile directory: made fresh before the browser starts, removed after it is gone
// (declared before the Child, so destroyed after it). A path that already exists is an error, and
// is never removed: it is not this browser's.
class ProfileDir {
public:
    explicit ProfileDir(std::filesystem::path dir) : dir_(std::move(dir)) {
        std::filesystem::create_directories(dir_.parent_path(), ec_);
        if (!ec_ && !std::filesystem::create_directory(dir_, ec_) && !ec_) {
            ec_ = std::make_error_code(std::errc::file_exists);
        }
        owned_ = !ec_;
    }

    ProfileDir(const ProfileDir&) = delete;
    ProfileDir& operator=(const ProfileDir&) = delete;
    ProfileDir(ProfileDir&&) = delete;
    ProfileDir& operator=(ProfileDir&&) = delete;

    ~ProfileDir() {
        if (owned_) {
            std::error_code ignored; // nothing to report to from a destructor; the dir is scratch
            std::filesystem::remove_all(dir_, ignored);
        }
    }

    [[nodiscard]] const std::error_code& error() const noexcept { return ec_; }

private:
    std::filesystem::path dir_;
    std::error_code ec_;
    bool owned_ = false;
};

// What the page said while it loaded.
struct Events {
    Look& look;
    bool loaded = false;
    std::unordered_map<std::string, std::string> urls{}; // request id → URL

    static void add(std::vector<std::string>& list, std::string_view line) {
        if (list.size() < kMaxListed) {
            list.push_back(cut(line, kMaxLine));
        } else if (list.size() == kMaxListed) {
            list.emplace_back("… more not shown");
        }
    }

    void take(const json::object& msg) {
        const auto method = str_at(msg, "method");
        const auto* params = obj_at(msg, "params");
        if (params == nullptr) {
            return;
        }
        if (method == "Page.loadEventFired") {
            loaded = true;
        } else if (method == "Runtime.consoleAPICalled" && str_at(*params, "type") == "error") {
            std::string text;
            if (const auto* args = params->if_contains("args");
                args != nullptr && args->is_array()) {
                for (const auto& a : args->get_array()) {
                    if (!a.is_object()) {
                        continue;
                    }
                    const auto& o = a.get_object();
                    const auto* v = o.if_contains("value");
                    std::string part(str_at(o, "description"));
                    if (v != nullptr) {
                        part = v->is_string() ? std::string(v->get_string()) : json::serialize(*v);
                    }
                    text += text.empty() ? part : " " + part;
                }
            }
            add(look.errors, text);
        } else if (method == "Runtime.exceptionThrown") {
            if (const auto* d = obj_at(*params, "exceptionDetails")) {
                const auto* e = obj_at(*d, "exception");
                const auto desc = e != nullptr ? str_at(*e, "description") : std::string_view{};
                add(look.errors, std::string(desc.empty() ? str_at(*d, "text") : desc));
            }
        } else if (method == "Log.entryAdded") {
            if (const auto* e = obj_at(*params, "entry"); e != nullptr &&
                                                          str_at(*e, "level") == "error" &&
                                                          str_at(*e, "source") != "network") {
                add(look.errors, std::string(str_at(*e, "text")));
            }
        } else if (method == "Network.requestWillBeSent") {
            // A redirect sends its request id again with the new URL: the failure is the last's.
            if (const auto* r = obj_at(*params, "request"); r != nullptr) {
                std::string id(str_at(*params, "requestId"));
                if (const auto it = urls.find(id); it != urls.end()) {
                    it->second = str_at(*r, "url");
                } else if (urls.size() < kMaxTracked) {
                    urls.emplace(std::move(id), str_at(*r, "url"));
                }
            }
        } else if (method == "Network.responseReceived") {
            if (const auto* r = obj_at(*params, "response")) {
                const auto* status = r->if_contains("status");
                const auto code =
                    status != nullptr && status->is_number() ? status->to_number<int>() : 0;
                if (code >= 400) {
                    add(look.failed, std::format("{} {}", code, str_at(*r, "url")));
                }
            }
        } else if (method == "Network.loadingFailed") {
            const auto it = urls.find(std::string(str_at(*params, "requestId")));
            add(look.failed,
                std::format("{} {}",
                            str_at(*params, "errorText"),
                            it != urls.end() ? std::string_view(it->second) : "(unknown URL)"));
        }
    }
};

struct WsUrl {
    std::string host; // host:port, for the handshake
    asio::ip::tcp::endpoint endpoint;
    std::string target;
};

// ws://127.0.0.1:PORT/devtools/browser/ID: always loopback, the browser was told so.
std::optional<WsUrl> parse_ws(std::string_view url) {
    constexpr std::string_view kScheme = "ws://";
    if (!url.starts_with(kScheme)) {
        return std::nullopt;
    }
    url.remove_prefix(kScheme.size());
    const auto slash = url.find('/');
    const auto authority = url.substr(0, slash);
    const auto colon = authority.rfind(':');
    if (slash == std::string_view::npos || colon == std::string_view::npos) {
        return std::nullopt;
    }
    std::uint16_t port = 0;
    const auto digits = authority.substr(colon + 1);
    if (std::from_chars(digits.data(), digits.data() + digits.size(), port).ec != std::errc{}) {
        return std::nullopt;
    }
    auto host = std::string(authority.substr(0, colon));
    if (host.starts_with('[') && host.ends_with(']')) {
        host = host.substr(1, host.size() - 2);
    }
    boost::system::error_code ec;
    const auto address = asio::ip::make_address(host, ec);
    if (ec || !address.is_loopback()) {
        return std::nullopt;
    }
    return WsUrl{.host = std::string(authority),
                 .endpoint = {address, port},
                 .target = std::string(url.substr(slash))};
}

// The browser's own output up to the line that says where DevTools listens.
asio::awaitable<std::expected<std::string, std::string>> listening(Child& child) {
    std::string seen;
    std::array<char, 4096> chunk{};
    for (;;) {
        if (const auto at = seen.find(kListening); at != std::string::npos) {
            if (const auto eol = seen.find('\n', at); eol != std::string::npos) {
                auto url = seen.substr(at + kListening.size(), eol - at - kListening.size());
                while (!url.empty() && (url.back() == '\r' || url.back() == ' ')) {
                    url.pop_back();
                }
                co_return url;
            }
        }
        if (seen.size() > kMaxBanner) {
            co_return std::unexpected(std::string("chrome: never said where DevTools listens"));
        }
        auto [ec, n] = co_await child.out().async_read_some(asio::buffer(chunk),
                                                            asio::as_tuple(asio::use_awaitable));
        seen.append(chunk.data(), n);
        if (ec) {
            const auto tail =
                std::string_view(seen).substr(seen.size() > 600 ? seen.size() - 600 : 0);
            co_return std::unexpected(
                std::format("chrome: exited before it opened a page: {}", cut(tail, 600)));
        }
    }
}

// The rest of the browser's output, read and dropped so its pipe never fills; ends at its exit.
// It owns the pipe: a read that completes after the Browser (and its Child) is gone reads on.
asio::awaitable<void> drain(asio::readable_pipe pipe) {
    std::array<char, 4096> chunk{};
    for (;;) {
        auto [ec, n] =
            co_await pipe.async_read_some(asio::buffer(chunk), asio::as_tuple(asio::use_awaitable));
        if (ec) {
            co_return;
        }
    }
}

using Wake = asio::experimental::concurrent_channel<void(boost::system::error_code)>;
using Reply = std::expected<json::object, std::string>;

struct Pending {
    explicit Pending(const asio::any_io_executor& ex) : wake(ex, 1) {}

    Wake wake;
    std::optional<Reply> reply;
};

// One tab's session: what its page said, and a wake for whoever waits on it.
struct Tab {
    explicit Tab(const asio::any_io_executor& ex) : wake(ex, 1) {}

    Wake wake;
    Look look;
    Events events{.look = look};
};

// The DevTools connection, shared with the coroutine that reads it: replies go to their caller by
// id, events to their tab by session id. Writes go one at a time.
struct Wire {
    explicit Wire(const asio::any_io_executor& ex) : ws(ex) {}

    Ws ws;
    Semaphore writing{1};
    std::mutex mutex;
    std::int64_t next = 1;
    std::unordered_map<std::int64_t, std::shared_ptr<Pending>> pending;
    std::unordered_map<std::string, std::shared_ptr<Tab>> tabs;
    std::optional<std::string> dead; // why the connection ended
};

void hang_up(Wire& w, std::string why) {
    const std::scoped_lock lock(w.mutex);
    if (!w.dead) {
        w.dead = std::move(why);
    }
    for (auto& [id, p] : w.pending) {
        (void)p->wake.try_send(boost::system::error_code{});
    }
    for (auto& [sid, t] : w.tabs) {
        (void)t->wake.try_send(boost::system::error_code{});
    }
}

asio::awaitable<void> read_loop(std::shared_ptr<Wire> w) {
    beast::flat_buffer buf;
    for (;;) {
        buf.clear();
        auto [ec, n] = co_await w->ws.async_read(buf, asio::as_tuple(asio::use_awaitable));
        if (ec) {
            hang_up(*w, std::format("chrome: the connection ended: {}", ec.message()));
            co_return;
        }
        boost::system::error_code pec;
        auto v = json::parse(beast::buffers_to_string(buf.data()), pec);
        if (pec || !v.is_object()) {
            continue;
        }
        const auto& msg = v.get_object();
        const std::scoped_lock lock(w->mutex);
        if (const auto* id = msg.if_contains("id"); id != nullptr && id->is_int64()) {
            if (const auto it = w->pending.find(id->get_int64()); it != w->pending.end()) {
                if (const auto* err = obj_at(msg, "error")) {
                    it->second->reply = std::unexpected(std::string(str_at(*err, "message")));
                } else {
                    const auto* result = obj_at(msg, "result");
                    it->second->reply = result != nullptr ? *result : json::object{};
                }
                (void)it->second->wake.try_send(boost::system::error_code{});
            }
        } else if (const auto it = w->tabs.find(std::string(str_at(msg, "sessionId")));
                   it != w->tabs.end()) {
            it->second->events.take(msg);
            (void)it->second->wake.try_send(boost::system::error_code{});
        }
    }
}

// One DevTools call; its reply, or why there is none.
asio::awaitable<Reply>
call(Wire& w, std::string_view method, json::object params = {}, std::string_view session = {}) {
    auto pending = std::make_shared<Pending>(co_await asio::this_coro::executor);
    std::int64_t id = 0;
    {
        const std::scoped_lock lock(w.mutex);
        if (w.dead) {
            co_return std::unexpected(*w.dead);
        }
        id = w.next++;
        w.pending.emplace(id, pending);
    }

    struct Forget {
        Wire& w;
        std::int64_t id;

        Forget(Wire& wire, std::int64_t n) : w(wire), id(n) {}

        Forget(const Forget&) = delete;
        Forget& operator=(const Forget&) = delete;
        Forget(Forget&&) = delete;
        Forget& operator=(Forget&&) = delete;

        ~Forget() {
            const std::scoped_lock lock(w.mutex);
            w.pending.erase(id);
        }
    } const forget{w, id};

    json::object msg{{"id", id}, {"method", method}, {"params", std::move(params)}};
    if (!session.empty()) {
        msg["sessionId"] = session;
    }
    const auto text = json::serialize(msg);
    {
        const auto permit = co_await w.writing.take();
        auto [ec, n] =
            co_await w.ws.async_write(asio::buffer(text), asio::as_tuple(asio::use_awaitable));
        if (ec) {
            co_return std::unexpected(
                std::format("chrome: the connection ended: {}", ec.message()));
        }
    }
    (void)co_await pending->wake.async_receive(asio::as_tuple(asio::use_awaitable));
    std::optional<Reply> got;
    std::string dead;
    {
        const std::scoped_lock lock(w.mutex);
        got = std::exchange(pending->reply, std::nullopt);
        dead = w.dead.value_or("chrome: cancelled");
    }
    if (!got.has_value()) {
        co_return std::unexpected(std::move(dead));
    }
    if (const auto& reply = *got; !reply.has_value()) {
        co_return std::unexpected(std::format("chrome: {} failed: {}", method, reply.error()));
    }
    co_return std::move(*got);
}

// A tab, from its creation to its close.
struct Opened {
    std::string target;
    std::string session;
    std::shared_ptr<Tab> tab;
};

// A new tab at `viewport` with what a look listens to enabled, then `url` loaded and settled.
asio::awaitable<std::expected<void, std::string>>
load(Wire& w, Opened& o, const std::string& url, Viewport viewport) {
    const auto ex = co_await asio::this_coro::executor;
    auto target = co_await call(w, "Target.createTarget", {{"url", "about:blank"}});
    if (!target) {
        co_return std::unexpected(target.error());
    }
    o.target = std::string(str_at(*target, "targetId"));
    auto attached =
        co_await call(w, "Target.attachToTarget", {{"targetId", o.target}, {"flatten", true}});
    if (!attached) {
        co_return std::unexpected(attached.error());
    }
    o.session = std::string(str_at(*attached, "sessionId"));
    o.tab = std::make_shared<Tab>(ex);
    {
        const std::scoped_lock lock(w.mutex);
        w.tabs.emplace(o.session, o.tab);
    }
    for (const auto* domain : {"Page.enable", "Runtime.enable", "Network.enable", "Log.enable"}) {
        if (auto r = co_await call(w, domain, {}, o.session); !r) {
            co_return std::unexpected(r.error());
        }
    }
    if (auto r = co_await call(w,
                               "Emulation.setDeviceMetricsOverride",
                               {{"width", viewport.width},
                                {"height", viewport.height},
                                {"deviceScaleFactor", 1},
                                {"mobile", viewport.mobile}},
                               o.session);
        !r) {
        co_return std::unexpected(r.error());
    }
    {
        const std::scoped_lock lock(w.mutex);
        o.tab->events.loaded = false;
    }
    auto nav = co_await call(w, "Page.navigate", {{"url", url}}, o.session);
    if (!nav) {
        co_return std::unexpected(nav.error());
    }
    if (const auto err = str_at(*nav, "errorText"); !err.empty()) {
        co_return std::unexpected(std::format("chrome: {}: {}", url, err));
    }
    for (;;) {
        {
            const std::scoped_lock lock(w.mutex);
            if (o.tab->events.loaded) {
                break;
            }
            if (w.dead) {
                co_return std::unexpected(*w.dead);
            }
        }
        auto [ec] = co_await o.tab->wake.async_receive(asio::as_tuple(asio::use_awaitable));
        if (ec) {
            co_return std::unexpected(std::string("chrome: cancelled"));
        }
    }
    asio::steady_timer settle(ex, kSettle);
    co_await settle.async_wait(asio::use_awaitable);
    co_return std::expected<void, std::string>{};
}

// A string the page's script returns; empty when it fails.
asio::awaitable<std::string> evaluate(Wire& w, const std::string& sid, std::string_view expr) {
    auto r =
        co_await call(w, "Runtime.evaluate", {{"expression", expr}, {"returnByValue", true}}, sid);
    const auto* res = r ? obj_at(*r, "result") : nullptr;
    co_return res != nullptr ? std::string(str_at(*res, "value")) : std::string();
}

asio::awaitable<std::expected<Look, std::string>>
look_in(Wire& w, Opened& o, std::string url, Viewport viewport) {
    if (auto loaded = co_await load(w, o, url, viewport); !loaded) {
        co_return std::unexpected(loaded.error());
    }
    auto title = co_await evaluate(w, o.session, "document.title");
    auto href = co_await evaluate(w, o.session, "location.href");
    auto tree = co_await call(w, "Accessibility.getFullAXTree", {}, o.session);
    if (!tree) {
        co_return std::unexpected(tree.error());
    }
    auto shot = co_await call(w, "Page.captureScreenshot", {{"format", "png"}}, o.session);
    if (!shot) {
        co_return std::unexpected(shot.error());
    }
    Look look;
    {
        const std::scoped_lock lock(w.mutex);
        look = std::move(o.tab->look);
    }
    look.title = std::move(title);
    look.final_url = std::move(href);
    if (const auto* nodes = tree->if_contains("nodes"); nodes != nullptr && nodes->is_array()) {
        constexpr std::size_t kMaxOutline = 16UZ * 1024;
        look.outline = ax_outline(nodes->get_array(), kMaxOutline);
    }
    look.png_base64 = std::string(str_at(*shot, "data"));
    if (look.png_base64.empty()) {
        co_return std::unexpected(std::string("chrome: an empty screenshot"));
    }
    co_return look;
}

asio::awaitable<std::expected<Rendered, std::string>>
render_in(Wire& w, Opened& o, std::string url) {
    if (auto loaded = co_await load(w, o, url, kDesktop); !loaded) {
        co_return std::unexpected(loaded.error());
    }
    Rendered out;
    out.final_url = co_await evaluate(w, o.session, "location.href");
    out.html = co_await evaluate(w, o.session, "document.documentElement.outerHTML");
    if (out.html.empty()) {
        co_return std::unexpected(std::format("chrome: {} rendered no document", url));
    }
    co_return out;
}

// Closes the tab, whatever became of its page. A browser that does not answer within the grace
// has stopped: the connection is closed, so every other call on it ends too.
asio::awaitable<void> close_tab(Wire& w, const Opened& o) {
    if (!o.session.empty()) {
        const std::scoped_lock lock(w.mutex);
        w.tabs.erase(o.session);
    }
    if (o.target.empty()) {
        co_return;
    }
    asio::steady_timer limit(co_await asio::this_coro::executor, kGrace);
    using namespace asio::experimental::awaitable_operators;
    const auto closed = co_await (call(w, "Target.closeTarget", {{"targetId", o.target}}) ||
                                  limit.async_wait(asio::use_awaitable));
    if (closed.index() == 1) {
        hang_up(w, "chrome: stopped answering");
        boost::system::error_code ignored; // the reader sees its read fail and ends
        beast::get_lowest_layer(w.ws).socket().close(ignored);
    }
}

// Roles that only group others: their children are shown at their place.
bool quiet(std::string_view role) {
    static constexpr std::array<std::string_view, 10> kQuiet{"generic",
                                                             "none",
                                                             "presentation",
                                                             "RootWebArea",
                                                             "WebArea",
                                                             "InlineTextBox",
                                                             "LineBreak",
                                                             "group",
                                                             "Section",
                                                             "paragraph"};
    return role.empty() || std::ranges::find(kQuiet, role) != kQuiet.end();
}

std::string_view value_of(const json::object& node, std::string_view key) {
    const auto* o = obj_at(node, key);
    return o != nullptr ? str_at(*o, "value") : std::string_view{};
}

} // namespace

struct Browser::Impl {
    Impl(Spec s, const asio::any_io_executor& ex)
        : spec(std::move(s)), profile(spec.profile_dir), wire(std::make_shared<Wire>(ex)) {}

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    ~Impl() {
        boost::system::error_code ignored; // the reader sees its read fail and ends
        beast::get_lowest_layer(wire->ws).socket().close(ignored);
    }

    Spec spec;
    ProfileDir profile;           // before the child: removed after it is gone
    std::unique_ptr<Child> child; // its tree killed in its destructor unless close() ran
    std::shared_ptr<Wire> wire;
    Semaphore tabs{kTabs};
};

Browser::Browser(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {
}

Browser::~Browser() = default;

namespace {

asio::awaitable<std::expected<void, std::string>> connect(Child& child, Wire& wire) {
    auto url = co_await listening(child);
    if (!url) {
        co_return std::unexpected(url.error());
    }
    const auto at = parse_ws(*url);
    if (!at) {
        co_return std::unexpected(std::format("chrome: not a loopback DevTools URL: {}", *url));
    }
    auto [cec] = co_await beast::get_lowest_layer(wire.ws).async_connect(
        at->endpoint, asio::as_tuple(asio::use_awaitable));
    if (cec) {
        co_return std::unexpected(std::format("chrome: connecting to DevTools: {}", cec.message()));
    }
    wire.ws.read_message_max(kMaxMessage);
    auto [hec] =
        co_await wire.ws.async_handshake(at->host, at->target, asio::as_tuple(asio::use_awaitable));
    if (hec) {
        co_return std::unexpected(std::format("chrome: DevTools handshake: {}", hec.message()));
    }
    co_return std::expected<void, std::string>{};
}

std::string too_slow(std::string_view url, std::chrono::milliseconds limit) {
    return std::format("chrome: {} did not finish loading within {} s",
                       url,
                       std::chrono::duration_cast<std::chrono::seconds>(limit).count());
}

} // namespace

asio::awaitable<std::expected<std::unique_ptr<Browser>, std::string>> Browser::launch(Spec spec) {
    const auto ex = co_await asio::this_coro::executor;
    auto impl = std::make_unique<Impl>(std::move(spec), ex);
    const auto& s = impl->spec;
    if (impl->profile.error()) {
        co_return std::unexpected(
            std::format("chrome: {}: {}", s.profile_dir.string(), impl->profile.error().message()));
    }
    std::vector<std::string> argv{s.exe.string(),
                                  "--headless=new",
                                  "--remote-debugging-address=127.0.0.1",
                                  "--remote-debugging-port=0",
                                  "--user-data-dir=" + s.profile_dir.string(),
                                  "--no-first-run",
                                  "--no-default-browser-check",
                                  "--disable-extensions",
                                  "--disable-gpu",
                                  "--hide-scrollbars",
                                  "--mute-audio"};
    if (::geteuid() == 0) {
        argv.emplace_back("--no-sandbox"); // Chrome refuses root (a container) otherwise
    }
    argv.emplace_back("about:blank");
    auto child = Child::spawn(ex,
                              SpawnSpec{.argv = std::move(argv),
                                        .cwd = s.profile_dir,
                                        .env = child_environment({}),
                                        .hooks = s.hooks});
    if (!child) {
        co_return std::unexpected(std::format("chrome: {}", child.error()));
    }
    impl->child = std::move(*child);
    impl->child->set_grace(kGrace);
    asio::steady_timer limit(ex, s.page_limit);
    using namespace asio::experimental::awaitable_operators;
    auto up =
        co_await (connect(*impl->child, *impl->wire) || limit.async_wait(asio::use_awaitable));
    if (up.index() == 1) {
        co_return std::unexpected(too_slow("about:blank", s.page_limit));
    }
    if (auto& r = std::get<0>(up); !r) {
        co_return std::unexpected(r.error());
    }
    asio::co_spawn(ex, read_loop(impl->wire), asio::detached);
    asio::co_spawn(ex, drain(std::move(impl->child->out())), asio::detached);
    co_return std::unique_ptr<Browser>(new Browser(std::move(impl)));
}

asio::awaitable<std::expected<Look, std::string>>
Browser::look(std::string url, Viewport viewport, std::chrono::steady_clock::time_point deadline) {
    const auto permit = co_await impl_->tabs.take();
    asio::steady_timer limit(co_await asio::this_coro::executor, deadline);
    Opened opened;
    using namespace asio::experimental::awaitable_operators;
    auto got = co_await (look_in(*impl_->wire, opened, url, viewport) ||
                         limit.async_wait(asio::use_awaitable));
    co_await close_tab(*impl_->wire, opened);
    if (got.index() == 1) {
        co_return std::unexpected(too_slow(url, impl_->spec.page_limit));
    }
    co_return std::get<0>(std::move(got));
}

asio::awaitable<std::expected<Rendered, std::string>> Browser::render(std::string url) {
    const auto permit = co_await impl_->tabs.take();
    asio::steady_timer limit(co_await asio::this_coro::executor, impl_->spec.page_limit);
    Opened opened;
    using namespace asio::experimental::awaitable_operators;
    auto got =
        co_await (render_in(*impl_->wire, opened, url) || limit.async_wait(asio::use_awaitable));
    co_await close_tab(*impl_->wire, opened);
    if (got.index() == 1) {
        co_return std::unexpected(too_slow(url, impl_->spec.page_limit));
    }
    co_return std::get<0>(std::move(got));
}

asio::awaitable<void> Browser::close() {
    boost::system::error_code ignored;
    beast::get_lowest_layer(impl_->wire->ws).socket().close(ignored);
    if (impl_->child) {
        (void)co_await impl_->child->kill_tree(kGrace);
    }
}

std::filesystem::path find_browser() {
    for (const auto* name :
         {"google-chrome", "google-chrome-stable", "chromium", "chromium-browser", "chrome"}) {
        if (auto p = find_program(name); !p.empty()) {
            return p;
        }
    }
    const char* home = std::getenv("HOME"); // NOLINT(concurrency-mt-unsafe): read-only after start
    if (home == nullptr) {
        return {};
    }
    std::error_code ec;
    const auto cache = std::filesystem::path(home) / ".cache" / "ms-playwright";
    std::filesystem::path best;
    for (const auto& e : std::filesystem::directory_iterator(cache, ec)) {
        if (!e.path().filename().string().starts_with("chromium-")) {
            continue; // not chromium_headless_shell: it cannot outline the same way
        }
        for (const auto* sub : {"chrome-linux64/chrome", "chrome-linux/chrome"}) {
            auto exe = e.path() / sub;
            if (::access(exe.c_str(), X_OK) == 0 && (best.empty() || exe > best)) {
                best = std::move(exe); // the newest download
            }
        }
    }
    return best;
}

std::string ax_outline(const json::array& nodes, std::size_t max) {
    std::unordered_map<std::string_view, const json::object*> by_id;
    by_id.reserve(nodes.size());
    for (const auto& n : nodes) {
        if (n.is_object()) {
            by_id.emplace(str_at(n.get_object(), "nodeId"), &n.get_object());
        }
    }

    struct At {
        const json::object* node;
        int depth;
        std::string_view parent_name; // the nearest shown ancestor's name
    };

    std::vector<At> stack;
    for (const auto& n : nodes) {
        if (n.is_object() && !n.get_object().contains("parentId")) {
            stack.push_back({&n.get_object(), 0, {}});
            break;
        }
    }
    std::string out;
    while (!stack.empty()) {
        const auto at = stack.back();
        stack.pop_back();
        const auto& node = *at.node;
        const auto* ignored = node.if_contains("ignored");
        const auto role = value_of(node, "role");
        const auto name = value_of(node, "name");
        int depth = at.depth;
        auto parent_name = at.parent_name;
        const bool hidden = ignored != nullptr && ignored->is_bool() && ignored->get_bool();
        const bool text = role == "StaticText";
        if (!hidden && !quiet(role) && !(text && (name.empty() || name == parent_name))) {
            std::string line(static_cast<std::size_t>(depth) * 2, ' ');
            if (text) {
                line += std::format("text \"{}\"", cut(name, kMaxName));
            } else {
                line += role;
                if (!name.empty()) {
                    line += std::format(" \"{}\"", cut(name, kMaxName));
                }
                if (const auto* props = node.if_contains("properties");
                    props != nullptr && props->is_array()) {
                    for (const auto& p : props->get_array()) {
                        if (p.is_object() && str_at(p.get_object(), "name") == "level") {
                            if (const auto* pv = obj_at(p.get_object(), "value");
                                pv != nullptr && pv->contains("value")) {
                                line += std::format(" level={}", json::serialize(pv->at("value")));
                            }
                        }
                    }
                }
                if (const auto value = value_of(node, "value"); !value.empty()) {
                    line += std::format(" value=\"{}\"", cut(value, kMaxName));
                }
            }
            if (out.size() + line.size() + 1 > max) {
                out += std::format("[outline cut at {} KB]", max / 1024);
                return out;
            }
            out += line;
            out += '\n';
            ++depth;
            parent_name = name;
        }
        if (const auto* kids = node.if_contains("childIds"); kids != nullptr && kids->is_array()) {
            // Reversed onto the stack, so the first child comes off first.
            for (const auto& id : std::views::reverse(kids->get_array())) {
                if (!id.is_string()) {
                    continue;
                }
                if (const auto found = by_id.find(id.get_string()); found != by_id.end()) {
                    stack.push_back({found->second, depth, parent_name});
                }
            }
        }
    }
    while (!out.empty() && out.back() == '\n') {
        out.pop_back();
    }
    return out;
}

namespace {

std::string png_bytes(std::string_view b64) {
    std::string out(3 * (b64.size() / 4), '\0');
    const auto n = EVP_DecodeBlock(reinterpret_cast<unsigned char*>(out.data()),
                                   reinterpret_cast<const unsigned char*>(b64.data()),
                                   static_cast<int>(b64.size()));
    if (n < 0) {
        return {};
    }
    // EVP_DecodeBlock counts the padding as zero bytes.
    auto size = static_cast<std::size_t>(n);
    for (auto it = b64.rbegin(); it != b64.rend() && *it == '=' && size > 0; ++it) {
        --size;
    }
    out.resize(size);
    return out;
}

void list(std::string& out, std::string_view what, const std::vector<std::string>& lines) {
    if (lines.empty()) {
        out += std::format("\n\n{}: none", what);
        return;
    }
    out += std::format("\n\n{}:", what);
    for (const auto& l : lines) {
        out += "\n- ";
        out += l;
    }
}

} // namespace

asio::awaitable<ToolResult> run_look(std::string url, Viewport viewport, Ctx& ctx) {
    auto exe = find_browser();
    if (exe.empty()) {
        co_return fail(std::format("web: {}", kNoBrowser));
    }
    const auto dir = ctx.scratch_dir / "web";
    const auto id = std::format("{:016x}", hash_bytes(std::format("{}\n{}", url, ctx.call_id)));
    // One limit for the whole look (decision 018): the browser's start counts against the page.
    const auto deadline = std::chrono::steady_clock::now() + Browser::kPageLimit;
    auto browser = co_await Browser::launch(
        {.exe = std::move(exe),
         .profile_dir = dir / ("chrome-" + id),
         .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit}});
    if (!browser) {
        co_return fail(std::format("## {}\nerror: {}", url, browser.error()));
    }
    auto got = co_await (*browser)->look(url, viewport, deadline);
    co_await (*browser)->close();
    if (!got) {
        co_return fail(std::format("## {}\nerror: {}", url, got.error()));
    }
    std::string out = std::format("## {}\ntitle: {}\nviewport: {}×{}{}",
                                  got->final_url.empty() ? url : got->final_url,
                                  got->title,
                                  viewport.width,
                                  viewport.height,
                                  viewport.mobile ? " (phone)" : "");
    out += "\n\noutline:\n";
    out +=
        got->outline.empty() ? "(empty: nothing on the page has a role or a name)" : got->outline;
    list(out, "console errors", got->errors);
    list(out, "failed requests", got->failed);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const auto png = dir / (id + ".png");
    auto saved = ec ? std::expected<void, std::string>(std::unexpected(ec.message()))
                    : write_private(png, png_bytes(got->png_base64));
    out += std::format("\n\nscreenshot: {}",
                       saved ? png.string() : std::format("not saved: {}", saved.error()));
    auto result = ok(std::move(out));
    result.image = Image{.media_type = "image/png", .base64 = std::move(got->png_base64)};
    co_return result;
}

} // namespace lol::tools::web
