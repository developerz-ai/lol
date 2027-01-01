#include "lol/tools/web/look.hpp"

#include "lol/config/scrub.hpp"
#include "lol/os/places.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/web/host.hpp"

#include <openssl/evp.h>
#include <unistd.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/readable_pipe.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/writable_pipe.hpp>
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
#include <vector>

namespace lol::tools::web {

namespace {

namespace asio = boost::asio;
namespace json = boost::json;

// A system library is missing. glibc's loader: "error while loading shared libraries: x"; musl's:
// "Error loading shared library x".
constexpr std::string_view kNoLibrary = "loading shared librar";
constexpr std::string_view kCannotStart = "chrome cannot start";
constexpr std::size_t kMaxListed = 20;                  // console errors, failed requests
constexpr std::size_t kMaxLine = 300;                   // each of them
constexpr std::size_t kMaxName = 120;                   // a name in the outline
constexpr std::size_t kMaxSaid = 600;                   // the end of the browser's own output
constexpr std::size_t kMaxTracked = 4096;               // request ids remembered for their URL
constexpr std::size_t kMaxMessage = 64UZ * 1024 * 1024; // a screenshot or a large tree
constexpr std::chrono::milliseconds kSettle{500};       // after the last request: late scripts
constexpr std::chrono::milliseconds kStuck{2000};       // a request without news: a stream, a poll
constexpr std::chrono::milliseconds kMaxSettle{8000};   // after load, however busy the page is
constexpr std::size_t kSomeText = 200;                  // less: a spinner, a challenge
constexpr std::chrono::milliseconds kGrace{500};
constexpr std::size_t kMaxOutline = 16UZ * 1024;  // of a page
constexpr std::size_t kMaxOutlines = 36UZ * 1024; // of one call: it stays under a result's cap
constexpr std::size_t kShownPictures = 4;         // of one call; more are saved and named
// Chrome takes its DevTools calls on fd 3 and answers on fd 4 (--remote-debugging-pipe): no port,
// so nothing else on the machine can drive it. A Child has pipes on 0, 1 and 2, so the shell moves
// them and becomes the browser.
constexpr const char* kOnPipes = R"(exec "$0" "$@" 3<&0 4>&1 </dev/null >&2)";

std::string cut(std::string_view s, std::size_t max, const config::Scrubber* known) {
    const auto shown = config::first_bytes(s, max, known);
    static constexpr std::string_view kNotOnOneLine = "\n\r\t";
    // A key that has one of them is known to nobody once that is a space.
    std::string out(shown.find_first_of(kNotOnOneLine) != std::string_view::npos
                        ? config::scrubbed_lines(shown, known)
                        : std::string(shown));
    std::ranges::replace_if(out, [](char c) { return kNotOnOneLine.contains(c); }, ' ');
    out += shown.size() < s.size() ? "…" : "";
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
    const config::Scrubber* known = nullptr;
    bool loaded = false;
    std::string frame{}; // the page's own, not an <iframe>'s
    int page_status = 0; // what the page itself answered, the last time it loaded
    std::unordered_map<std::string, std::string> urls{}; // requests under way: id → URL
    std::chrono::steady_clock::time_point last{};        // when one started or ended, or the load

    void add(std::vector<std::string>& list, std::string_view line) const {
        if (list.size() < kMaxListed) {
            list.push_back(cut(without_login(line), kMaxLine, known));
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
        if (method == "Page.loadEventFired" || method == "Network.requestWillBeSent" ||
            method == "Network.loadingFinished" || method == "Network.loadingFailed") {
            last = std::chrono::steady_clock::now();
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
                if (str_at(*params, "type") == "Document" && str_at(*params, "frameId") == frame) {
                    page_status = code;
                }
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
            if (it != urls.end()) {
                urls.erase(it);
            }
        } else if (method == "Network.loadingFinished") {
            urls.erase(std::string(str_at(*params, "requestId")));
        }
    }
};

using Wake = asio::experimental::concurrent_channel<void(boost::system::error_code)>;
using Reply = std::expected<json::object, std::string>;

struct Pending {
    explicit Pending(const asio::any_io_executor& ex) : wake(ex, 1) {}

    Wake wake;
    std::optional<Reply> reply;
};

// One tab's session: what its page said, and a wake for whoever waits on it.
struct Tab {
    Tab(const asio::any_io_executor& ex, const config::Scrubber* known)
        : wake(ex, 1), events{.look = look, .known = known} {}

    Wake wake;
    Look look;
    Events events;
};

// The DevTools connection: JSON messages, each ended by a NUL, over two pipes. Shared with the
// coroutines that read it: replies go to their caller by id, events to their tab by session id.
// Writes go one at a time.
struct Wire {
    Wire(const asio::any_io_executor& ex, const config::Scrubber* keys)
        : to(ex), from(ex), said_all(ex, 1), known(keys) {}

    asio::writable_pipe to;
    asio::readable_pipe from;
    Semaphore writing{1};
    Wake said_all; // the browser's own output has ended
    const config::Scrubber* known;
    std::mutex mutex;
    std::int64_t next = 1;
    std::unordered_map<std::int64_t, std::shared_ptr<Pending>> pending;
    std::unordered_map<std::string, std::shared_ptr<Tab>> tabs;
    std::string said;                // the end of the browser's own output
    std::optional<std::string> dead; // why the connection ended

    // Both pipes: the reader sees its read fail and ends; the browser sees the end of its input.
    void close() {
        boost::system::error_code ignored; // nothing left to do with either
        to.close(ignored);
        from.close(ignored);
    }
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

// A message goes to who waits for it. Returns the session whose page opened a dialog, when it says
// so.
std::string deliver(Wire& w, std::string_view text) {
    boost::system::error_code ec;
    const auto v = json::parse(text, ec);
    if (ec || !v.is_object()) {
        return {};
    }
    const auto& msg = v.get_object();
    const std::scoped_lock lock(w.mutex);
    if (const auto* id = msg.if_contains("id"); id != nullptr && id->is_int64()) {
        if (const auto it = w.pending.find(id->get_int64()); it != w.pending.end()) {
            if (const auto* err = obj_at(msg, "error")) {
                it->second->reply = std::unexpected(std::string(str_at(*err, "message")));
            } else {
                const auto* result = obj_at(msg, "result");
                it->second->reply = result != nullptr ? *result : json::object{};
            }
            (void)it->second->wake.try_send(boost::system::error_code{});
        }
    } else if (const auto it = w.tabs.find(std::string(str_at(msg, "sessionId")));
               it != w.tabs.end()) {
        it->second->events.take(msg);
        (void)it->second->wake.try_send(boost::system::error_code{});
        if (str_at(msg, "method") == "Page.javascriptDialogOpening") {
            return it->first;
        }
    }
    return {};
}

// The browser's own output, kept to its last bytes: why it ended, when it ends early. Far more of
// them than are shown: a key may come in two reads, and what is left of one that lost its start
// here is known to nobody, but too far from the end to be shown.
asio::awaitable<void> listen(asio::readable_pipe pipe, std::shared_ptr<Wire> w) {
    std::array<char, 4096> chunk{};
    for (;;) {
        auto awaited =
            co_await pipe.async_read_some(asio::buffer(chunk), asio::as_tuple(asio::use_awaitable));
        auto& [ec, n] = awaited;
        const std::scoped_lock lock(w->mutex);
        w->said.append(chunk.data(), n);
        const auto kept = kMaxSaid + config::longest_secret(w->known);
        if (w->said.size() > 2 * kept) {
            w->said.erase(0, w->said.size() - kept);
        }
        if (ec) {
            (void)w->said_all.try_send(boost::system::error_code{});
            co_return;
        }
    }
}

asio::awaitable<Reply>
call(Wire& w, std::string_view method, json::object params = {}, std::string_view session = {});

// A page that opens an alert() stands still, its load too, until somebody answers it.
asio::awaitable<void> dismiss_dialog(std::shared_ptr<Wire> w, std::string session) {
    (void)co_await call(*w, "Page.handleJavaScriptDialog", {{"accept", true}}, session);
}

asio::awaitable<void> read_loop(std::shared_ptr<Wire> w) {
    std::string buf;
    std::vector<char> chunk(64UZ * 1024);
    bool spoke = false;
    for (;;) {
        auto awaited = co_await w->from.async_read_some(asio::buffer(chunk),
                                                        asio::as_tuple(asio::use_awaitable));
        auto& [ec, n] = awaited;
        const std::string_view fresh(chunk.data(), n);
        std::size_t at = 0;
        for (auto end = fresh.find('\0'); end != std::string_view::npos;
             end = fresh.find('\0', at)) {
            buf.append(fresh.substr(at, end - at));
            if (auto session = deliver(*w, buf); !session.empty()) {
                asio::co_spawn(co_await asio::this_coro::executor,
                               dismiss_dialog(w, std::move(session)),
                               asio::detached);
            }
            buf.clear();
            at = end + 1;
            spoke = true;
        }
        buf.append(fresh.substr(at));
        if (!ec && buf.size() <= kMaxMessage) {
            continue;
        }
        if (spoke || !ec || ec == asio::error::operation_aborted) {
            hang_up(*w,
                    ec ? std::format("chrome: the connection ended: {}", ec.message())
                       : std::string("chrome: a message over 64 MiB"));
            co_return;
        }
        // It ended without a word here: its last words are on its own output.
        asio::steady_timer limit(co_await asio::this_coro::executor, kGrace);
        using namespace asio::experimental::awaitable_operators;
        (void)co_await (w->said_all.async_receive(asio::use_awaitable) ||
                        limit.async_wait(asio::use_awaitable));
        std::string said;
        {
            const std::scoped_lock lock(w->mutex);
            said = cut(config::last_bytes(w->said, kMaxSaid, w->known), kMaxSaid, w->known);
        }
        said.erase(said.find_last_not_of(' ') + 1); // the end of its last line
        hang_up(*w,
                std::format("{}: {}",
                            said.contains(kNoLibrary) ? kCannotStart
                                                      : "chrome: exited before it opened a page",
                            said));
        co_return;
    }
}

// One DevTools call; its reply, or why there is none.
asio::awaitable<Reply>
call(Wire& w, std::string_view method, json::object params, std::string_view session) {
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
    auto text = json::serialize(msg);
    text.push_back('\0');
    {
        const auto permit = co_await w.writing.take();
        for (std::size_t at = 0; at < text.size();) {
            auto awaited =
                co_await w.to.async_write_some(asio::buffer(text.data() + at, text.size() - at),
                                               asio::as_tuple(asio::use_awaitable));
            auto& [ec, n] = awaited;
            if (ec) {
                break; // it has gone: the reader knows why, and wakes this call
            }
            at += n;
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

// A string the page's script returns; empty when it fails.
asio::awaitable<std::string> evaluate(Wire& w, const std::string& sid, std::string_view expr) {
    auto r =
        co_await call(w, "Runtime.evaluate", {{"expression", expr}, {"returnByValue", true}}, sid);
    const auto* res = r ? obj_at(*r, "result") : nullptr;
    co_return res != nullptr ? std::string(str_at(*res, "value")) : std::string();
}

asio::awaitable<bool> has_text(Wire& w, const std::string& sid) {
    const auto length = co_await evaluate(
        w, sid, "String(document.body ? document.body.innerText.trim().length : 0)");
    std::size_t n = 0;
    std::from_chars(length.data(), length.data() + length.size(), n);
    co_return n >= kSomeText;
}

// Until the page has stopped fetching: one that builds itself asks for its data after the load
// event. `for_text`: one with hardly any text gets longer, as a challenge that lets the browser
// through loads the real page a second later.
asio::awaitable<void> settle(Wire& w, const Opened& o, bool for_text) {
    using Clock = std::chrono::steady_clock;
    const auto end = Clock::now() + kMaxSettle;
    asio::steady_timer t(co_await asio::this_coro::executor);
    for (;;) {
        Clock::time_point last;
        bool busy = false;
        {
            const std::scoped_lock lock(w.mutex);
            if (w.dead) {
                co_return; // the next call says why
            }
            last = o.tab->events.last;
            busy = !o.tab->events.urls.empty();
        }
        auto next = last + (busy ? kStuck : kSettle);
        if (const auto now = Clock::now(); now >= next) {
            if (now >= last + kStuck || !for_text || co_await has_text(w, o.session)) {
                co_return;
            }
            next = now + kSettle;
        }
        if (Clock::now() >= end) {
            co_return;
        }
        t.expires_at(std::min(next, end));
        co_await t.async_wait(asio::use_awaitable);
    }
}

// A new tab at `viewport` with what a look listens to enabled, then `url` loaded and settled.
asio::awaitable<std::expected<void, std::string>>
load(Wire& w, Opened& o, const std::string& url, Viewport viewport, bool for_text) {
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
    o.tab = std::make_shared<Tab>(ex, w.known);
    o.tab->events.frame = o.target; // a tab's main frame has its id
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
        o.tab->events.urls.clear(); // about:blank's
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
        auto awaited = co_await o.tab->wake.async_receive(asio::as_tuple(asio::use_awaitable));
        auto& [ec] = awaited;
        if (ec) {
            co_return std::unexpected(std::string("chrome: cancelled"));
        }
    }
    co_await settle(w, o, for_text);
    co_return std::expected<void, std::string>{};
}

asio::awaitable<std::expected<Look, std::string>>
look_in(Wire& w, Opened& o, std::string url, Viewport viewport) {
    if (auto loaded = co_await load(w, o, url, viewport, false); !loaded) {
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
        look.outline = ax_outline(nodes->get_array(), kMaxOutline, w.known);
    }
    look.png_base64 = std::string(str_at(*shot, "data"));
    if (look.png_base64.empty()) {
        co_return std::unexpected(std::string("chrome: an empty screenshot"));
    }
    co_return look;
}

asio::awaitable<std::expected<Rendered, std::string>>
render_in(Wire& w, Opened& o, std::string url) {
    if (auto loaded = co_await load(w, o, url, kDesktop, true); !loaded) {
        co_return std::unexpected(loaded.error());
    }
    Rendered out;
    out.final_url = co_await evaluate(w, o.session, "location.href");
    out.html = co_await evaluate(w, o.session, "document.documentElement.outerHTML");
    if (out.html.empty()) {
        co_return std::unexpected(std::format("chrome: {} rendered no document", url));
    }
    const std::scoped_lock lock(w.mutex);
    out.status = o.tab->events.page_status;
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
        w.close();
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
        : spec(std::move(s))
        , profile(spec.profile_dir)
        , wire(std::make_shared<Wire>(ex, spec.known)) {}

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    ~Impl() { wire->close(); }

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

std::string too_slow(std::string_view url, std::chrono::milliseconds limit) {
    return std::format("chrome: {} did not finish loading within {} s",
                       url,
                       std::chrono::duration_cast<std::chrono::seconds>(limit).count());
}

// What a page gave, or why there is none, without the login that its URL was opened with.
template <typename Page>
std::expected<Page, std::string> shown_of(std::expected<Page, std::string> got) {
    if (!got) {
        return std::unexpected(without_login(got.error()));
    }
    got->final_url = without_login(got->final_url);
    return got;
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
    std::vector<std::string> argv{"/bin/sh",
                                  "-c",
                                  kOnPipes,
                                  s.exe.string(),
                                  "--headless=new",
                                  "--remote-debugging-pipe",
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
    auto child =
        Child::spawn(ex,
                     SpawnSpec{.argv = std::move(argv),
                               .cwd = s.profile_dir,
                               .env = child_environment({.strip = s.secret_env, .set = {}}),
                               .stdin_pipe = true,
                               .separate_stderr = true,
                               .hooks = s.hooks});
    if (!child) {
        co_return std::unexpected(std::format("chrome: {}", child.error()));
    }
    impl->child = std::move(*child);
    impl->child->set_grace(kGrace);
    impl->wire->to = std::move(*impl->child->in());
    impl->wire->from = std::move(impl->child->out());
    asio::co_spawn(ex, listen(std::move(*impl->child->err()), impl->wire), asio::detached);
    asio::co_spawn(ex, read_loop(impl->wire), asio::detached);
    asio::steady_timer limit(ex, s.page_limit);
    using namespace asio::experimental::awaitable_operators;
    auto up =
        co_await (call(*impl->wire, "Browser.getVersion") || limit.async_wait(asio::use_awaitable));
    if (up.index() == 1) {
        co_return std::unexpected(too_slow("about:blank", s.page_limit));
    }
    if (auto& r = std::get<0>(up); !r) {
        if (r.error().starts_with(kCannotStart)) {
            const bool rooted = co_await has_root(s.hooks, s.secret_env);
            co_return std::unexpected(no_browser(r.error(), "install-deps chromium", rooted));
        }
        co_return std::unexpected(r.error());
    }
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
        co_return std::unexpected(too_slow(without_login(url), impl_->spec.page_limit));
    }
    co_return shown_of(std::get<0>(std::move(got)));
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
        co_return std::unexpected(too_slow(without_login(url), impl_->spec.page_limit));
    }
    co_return shown_of(std::get<0>(std::move(got)));
}

asio::awaitable<void> Browser::close() {
    impl_->wire->close();
    if (impl_->child) {
        (void)co_await impl_->child->kill_tree(kGrace);
    }
}

asio::awaitable<bool> has_root(SpawnHooks hooks, std::vector<std::string> secret_env) {
    constexpr std::chrono::milliseconds kPatience{5'000}; // sudo may ask a server for its rules
    if (!os::kBrowserNeedsRoot || ::geteuid() == 0) {
        co_return true;
    }
    SpawnSpec spec{.argv = {"sudo", "-n", "true"},
                   .cwd = "/",
                   .env = child_environment({.strip = std::move(secret_env), .set = {}}),
                   .hooks = std::move(hooks)};
    // What it says is for nobody.
    const auto ran = co_await run_command(std::move(spec), nullptr, 256, kPatience);
    co_return ran && ran->exit_code == 0;
}

std::string no_browser(std::string_view why, std::string_view fix, bool rooted) {
    if (!rooted) { // "no browser can run on this machine": the judge's filter looks for these words
        return std::format("{}: no browser can run on this machine, so do not try to get one: go "
                           "on without, and say in your report that nobody has seen the pages",
                           why);
    }
    return std::format(
        "{}: {}npx playwright {}; {}use a browser MCP tool if you have one, else go on "
        "without a browser and say so in your report",
        why,
        os::kBrowserNeedsRoot ? "as root, " : "",
        fix,
        os::kBrowserNeedsRoot ? "without root, " : "or ");
}

std::filesystem::path find_browser() {
    for (const auto* name :
         {"google-chrome", "google-chrome-stable", "chromium", "chromium-browser", "chrome"}) {
        if (auto p = find_program(name); !p.empty()) {
            return p;
        }
    }
    for (const std::filesystem::path app : os::kBrowsers) {
        if (::access(app.c_str(), X_OK) == 0) {
            return app;
        }
    }
    const char* home = std::getenv("HOME"); // NOLINT(concurrency-mt-unsafe): read-only after start
    if (home == nullptr) {
        return {};
    }
    std::error_code ec;
    const auto cache = std::filesystem::path(home) / os::kPlaywrightCache;
    std::filesystem::path best;
    for (const auto& e : std::filesystem::directory_iterator(cache, ec)) {
        if (!e.path().filename().string().starts_with("chromium-")) {
            continue; // not chromium_headless_shell: it cannot outline the same way
        }
        for (const auto sub : os::kPlaywrightChrome) {
            auto exe = e.path() / sub;
            if (::access(exe.c_str(), X_OK) == 0 && (best.empty() || exe > best)) {
                best = std::move(exe); // the newest download
            }
        }
    }
    return best;
}

std::string ax_outline(const json::array& nodes, std::size_t max, const config::Scrubber* known) {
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
                line += std::format("text \"{}\"", cut(name, kMaxName, known));
            } else {
                line += role;
                if (!name.empty()) {
                    line += std::format(" \"{}\"", cut(name, kMaxName, known));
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
                    line += std::format(" value=\"{}\"", cut(value, kMaxName, known));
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

namespace {

struct Seen {
    std::string text;
    std::string png_base64{}; // empty: the page could not be looked at
    std::string saved{};      // where the picture is, or why it is not on disk
};

// What a page showed, its picture saved as `png`. Of its outline at most `room` bytes.
Seen describe(const LookAt& page,
              std::expected<Look, std::string> got,
              const std::filesystem::path& png,
              std::size_t room) {
    if (!got) {
        return {.text = std::format("## {}\nerror: {}", without_login(page.url), got.error())};
    }
    auto outline = std::move(got->outline);
    if (outline.size() > room) {
        outline.resize(outline.rfind('\n', room) + 1); // npos + 1: no line fits
        outline += std::format("[outline cut at {} KB]", room / 1024);
    }
    Seen seen{.text = std::format(
                  "## {}\ntitle: {}\nviewport: {}×{}{}\n\noutline:\n{}",
                  got->final_url.empty() ? without_login(page.url) : got->final_url,
                  got->title,
                  page.viewport.width,
                  page.viewport.height,
                  page.viewport.mobile ? " (phone)" : "",
                  outline.empty() ? "(empty: nothing on the page has a role or a name)" : outline)};
    list(seen.text, "console errors", got->errors);
    list(seen.text, "failed requests", got->failed);
    std::error_code ec;
    std::filesystem::create_directories(png.parent_path(), ec);
    const auto saved = ec ? std::expected<void, std::string>(std::unexpected(ec.message()))
                          : write_private(png, png_bytes(got->png_base64));
    seen.saved = saved ? png.string() : std::format("not saved: {}", saved.error());
    seen.png_base64 = std::move(got->png_base64);
    return seen;
}

} // namespace

asio::awaitable<ToolResult> run_look(std::vector<LookAt> pages, Ctx& ctx) {
    auto exe = find_browser();
    if (exe.empty()) {
        SpawnHooks hooks{.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit};
        const bool rooted = co_await has_root(std::move(hooks), ctx.services.secret_env);
        co_return fail(std::format(
            "web: {}",
            no_browser("no Chrome or Chromium", "install --with-deps chromium", rooted)));
    }
    const auto dir = ctx.scratch_dir / "web";
    const auto id = [&](std::size_t i) { // by its place too: a page may be asked for twice
        return std::format(
            "{:016x}",
            hash_bytes(std::format(
                "{}\n{}\n{}\n{}", pages[i].url, pages[i].viewport.width, ctx.call_id, i)));
    };
    // One limit for the whole look (decision 018): the browser's start counts against the page.
    const auto began = std::chrono::steady_clock::now();
    auto browser = co_await Browser::launch(
        {.exe = std::move(exe),
         .profile_dir = dir / ("chrome-" + id(0)),
         .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit},
         .secret_env = ctx.services.secret_env,
         .known = ctx.services.known()});
    if (!browser) {
        co_return fail(
            std::format("## {}\nerror: {}", without_login(pages.front().url), browser.error()));
    }
    // The pages side by side, as many as there are tabs; those that wait for one get their own 20
    // s.
    const auto ex = co_await asio::this_coro::executor;
    using Op = decltype(asio::co_spawn(ex, (*browser)->look({}, kDesktop, began), asio::deferred));
    std::vector<Op> looks;
    looks.reserve(pages.size());
    for (const auto& page : pages) {
        const auto turn = static_cast<int>(looks.size() / Browser::kTabs) + 1;
        looks.push_back(asio::co_spawn(
            ex,
            (*browser)->look(page.url, page.viewport, began + turn * Browser::kPageLimit),
            asio::deferred));
    }
    auto awaited = co_await asio::experimental::make_parallel_group(std::move(looks))
                       .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
    auto& [order, errors, got] = awaited;
    for (const auto& e : errors) {
        if (e) {
            std::rethrow_exception(e); // cancelled: the Browser goes with this frame
        }
    }
    co_await (*browser)->close();
    ToolResult result;
    result.is_error = true;
    std::vector<Image> pictures;
    for (std::size_t i = 0; i < pages.size(); ++i) {
        auto seen = describe(pages[i],
                             std::move(got[i]),
                             dir / (id(i) + ".png"),
                             std::min(kMaxOutline, kMaxOutlines / pages.size()));
        result.content += result.content.empty() ? "" : "\n\n";
        result.content += seen.text;
        if (seen.png_base64.empty()) {
            continue;
        }
        result.is_error = false; // one page that was seen is a result to read
        const bool shown = pictures.size() < kShownPictures;
        result.content += std::format(
            "\n\nscreenshot: {}{}", seen.saved, shown ? "" : " (not shown here: `read` it)");
        if (shown) {
            pictures.push_back({.media_type = "image/png", .base64 = std::move(seen.png_base64)});
        }
    }
    if (!pictures.empty()) {
        result.image = std::move(pictures.front());
        pictures.erase(pictures.begin());
        result.more_images = std::move(pictures);
    }
    co_return result;
}

} // namespace lol::tools::web
