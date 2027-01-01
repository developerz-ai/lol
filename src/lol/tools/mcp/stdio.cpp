#include "lol/tools/mcp/stdio.hpp"

#include "lol/config/scrub.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/result.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/write.hpp>
#include <boost/json/error.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <array>
#include <csignal>
#include <deque>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <utility>

namespace lol::tools::mcp {

namespace asio = boost::asio;
namespace json = boost::json;

namespace {

constexpr std::array<std::string_view, 22> kEnvFloor{
    "PATH",
    "HOME",
    "USER",
    "LOGNAME",
    "LANG",
    "LC_ALL",
    "LC_CTYPE",
    "TZ",
    "TMPDIR",
    // Where a program keeps its files. Without the runtime dir ulsp misses the daemon the user's
    // editor shares, and starts a second one with an index of its own.
    "XDG_RUNTIME_DIR",
    "XDG_CACHE_HOME",
    "XDG_CONFIG_HOME",
    "XDG_DATA_HOME",
    "XDG_STATE_HOME",
    "HTTP_PROXY",
    "HTTPS_PROXY",
    "NO_PROXY",
    "http_proxy",
    "https_proxy",
    "no_proxy",
    "SSL_CERT_FILE",
    "SSL_CERT_DIR",
};

constexpr std::size_t kStderrTail = 8UZ * 1024;
constexpr std::size_t kLastWords = 5;      // lines of it
constexpr std::size_t kLogLineBytes = 200; // of one on stdout, which may be as long as any message
constexpr std::size_t kReadChunk = 64UZ * 1024;

bool is_blank(std::string_view line) {
    return line.find_first_not_of(" \t\r") == std::string_view::npos;
}

// Blank ones not counted, and left out.
std::vector<std::string_view> last_lines(std::string_view text, std::size_t n) {
    std::vector<std::string_view> out;
    for (auto end = text.size(); out.size() < n && end != std::string_view::npos;) {
        const auto before = text.substr(0, end).rfind('\n'); // npos + 1: 0
        const auto line = text.substr(before + 1, end - (before + 1));
        if (!is_blank(line)) {
            out.push_back(line.ends_with('\r') ? line.substr(0, line.size() - 1) : line);
        }
        end = before;
    }
    std::ranges::reverse(out);
    return out;
}

// Shorter than config::kMinSecretLength: these are the server's own, in what it says itself.
constexpr std::size_t kMinSecret = 4;

class StdioTransport final : public Transport, public std::enable_shared_from_this<StdioTransport> {
public:
    StdioTransport(asio::any_io_executor ex,
                   std::unique_ptr<Child> child,
                   std::string name,
                   StdioOptions options,
                   std::span<const std::string> credentials)
        : ex_(std::move(ex))
        , child_(std::move(child))
        , name_(std::move(name))
        , all_read_(ex_)
        , options_(options)
        , own_(credentials, 1) { // start_stdio() left out the shorter ones
        child_->set_grace(options_.kill_grace);
    }

    StdioTransport(const StdioTransport&) = delete;
    StdioTransport& operator=(const StdioTransport&) = delete;
    StdioTransport(StdioTransport&&) = delete;
    StdioTransport& operator=(StdioTransport&&) = delete;
    ~StdioTransport() override = default; // child_'s destructor runs the ladder if never closed

    void begin() {
        asio::co_spawn(ex_, read_loop(shared_from_this()), asio::detached);
        asio::co_spawn(ex_, drain_stderr(shared_from_this()), asio::detached);
        asio::co_spawn(ex_, watch(shared_from_this()), asio::detached);
    }

    asio::awaitable<std::expected<json::value, RpcError>>
    request(std::string method, json::value params, Clock::time_point deadline) override {
        if (!alive_ && !telling()) {
            co_return std::unexpected(
                RpcError{.kind = RpcError::Kind::transport, .message = diagnostics()});
        }
        if (Clock::now() >= deadline) {
            co_return std::unexpected(RpcError{.kind = RpcError::Kind::timeout,
                                               .message = std::format("{} got no answer", method)});
        }
        const auto id = next_id_++;
        if (pending_.empty()) {
            strange_.clear();
        }
        Pending p{.timer = asio::steady_timer(ex_, deadline), .result = std::nullopt};
        pending_.emplace(id, &p);
        if (alive_) { // else it waits for the reason alone
            enqueue(json::serialize(make_request(id, method, std::move(params))), id);
        }
        (void)co_await p.timer.async_wait(asio::as_tuple(asio::use_awaitable));
        pending_.erase(id);
        if (p.result) {
            co_return std::move(*p.result);
        }
        const auto cs = co_await asio::this_coro::cancellation_state;
        const bool cancelled = cs.cancelled() != asio::cancellation_type::none;
        if (cancelled) {
            // The cleanup below must run to the end: a cancelled state would throw at its first
            // co_await and leave a server that stopped reading alive. Reported as cancelled after.
            co_await asio::this_coro::reset_cancellation_state();
        }
        switch (withdraw(id)) {
        case Withdrawn::unsent:
            break; // the server never saw it: nothing to cancel, and it will never be sent
        case Withdrawn::writing:
            // stdin did not take one line within the whole request budget: the server stopped
            // reading, and a half-written line cannot be taken back. Close it.
            die(std::format("the server stopped reading its stdin ({} not delivered)", method));
            (void)co_await child_->kill_tree(options_.kill_grace);
            break;
        case Withdrawn::sent:
            // Let the server stop computing what nobody will read.
            enqueue(json::serialize(make_notification(
                "notifications/cancelled",
                json::object{{"requestId", id}, {"reason", cancelled ? "cancelled" : "timeout"}})));
            break;
        }
        if (cancelled) {
            co_return std::unexpected(
                RpcError{.kind = RpcError::Kind::cancelled, .message = method});
        }
        co_return std::unexpected(
            RpcError{.kind = RpcError::Kind::timeout,
                     .message = std::format("{} got no answer{}", method, strange_)});
    }

    asio::awaitable<std::expected<void, RpcError>>
    notify(std::string method, json::value params, Clock::time_point /*deadline*/) override {
        // Queued, not awaited: the write loop owns delivery and dies on a write error.
        if (!alive_ && !telling()) {
            co_return std::unexpected(
                RpcError{.kind = RpcError::Kind::transport, .message = diagnostics()});
        }
        if (alive_) { // else the next request says why it went nowhere
            enqueue(json::serialize(make_notification(method, std::move(params))));
        }
        co_return std::expected<void, RpcError>{};
    }

    void on_notification(NotificationFn fn) override { on_notification_ = std::move(fn); }

    asio::awaitable<void> close(Clock::time_point by) override {
        if (by < close_by_) {
            close_by_ = by;
            if (exit_timer_) { // closing already: no more waiting for a voluntary exit
                exit_timer_->cancel();
            }
        }
        if (closed_) {
            co_return;
        }
        closed_ = true;
        // Dead for new requests at once: the writer would drop them on the closed pipe and they
        // would wait out their whole deadline.
        alive_ = false;
        if (dead_reason_.empty()) {
            dead_reason_ = "closed";
        }
        auto self = shared_from_this();
        fail_all("closed");
        // Spec order: stdin closed → wait for a voluntary exit → the shared kill ladder.
        close_stdin();
        (void)co_await reap(self);
        close_pipes();
    }

    void ask_to_stop() noexcept override {
        closed_ = true;
        alive_ = false;
        // Not reaped yet: its pid is still its own.
        if (!child_->reaped()) {
            (void)::kill(-child_->pid(), SIGTERM); // ESRCH: gone, which is the goal
        }
    }

    void kill_now(Clock::time_point by) noexcept override {
        closed_ = true;
        alive_ = false;
        fail_all("closed");
        (void)child_->kill_tree_sync(until(by, options_.kill_grace));
        close_pipes();
    }

    bool alive() const override { return alive_; }

    std::string diagnostics() const override {
        std::string out = dead_reason_.empty() ? std::string("connection closed") : dead_reason_;
        if (const auto said = last_words(stderr_tail_, kStderrTail, kStderrTail); !said.empty()) {
            out += "; stderr: " + said;
        } else if (const auto printed = last_words(printed_, printed_max(), kLogLineBytes);
                   !printed.empty()) {
            // Banners and logs, for some servers the reason they end.
            out += "; stdout: " + printed;
        }
        return out;
    }

private:
    [[nodiscard]] const config::Scrubber* known() const {
        return options_.scrubber ? options_.scrubber() : nullptr;
    }

    // Where lol's keys are in what the server said, and its own credentials (each env value it was
    // given). Both in the text as it is: one may be a part of the other.
    [[nodiscard]] config::Scrubber::Found secrets_in(std::string_view text) const {
        auto found = config::secrets_in_lines(text, known());
        found.add(own_.find_lines(text).spans);
        return found;
    }

    // How far a cut must see to know what it goes through.
    [[nodiscard]] std::size_t reach() const {
        return std::max(config::longest_secret(known()), config::longest_secret(&own_));
    }

    // The last lines of the last `max` bytes of what is held (keep_end, with reach() in front), the
    // first `width` bytes of each. All of it is searched, and marked before a line is picked: by
    // one line, or by what a cut leaves of it, nobody knows a key.
    [[nodiscard]] std::string
    last_words(std::string_view held, std::size_t max, std::size_t width) const {
        const auto from = simd::utf8_floor(held, held.size() - std::min(held.size(), max));
        const auto shown = config::Scrubber::without(held, secrets_in(held), from);
        std::string out;
        for (const auto line : last_lines(shown, kLastWords)) {
            out += out.empty() ? "" : "\n";
            out += config::first_marked(line, width);
        }
        return out;
    }

    // A line on stdout that is no message. The start of one may be shown. What never is, the rest
    // of a long one and the blank ones behind it, may have a part of a key that goes on in what is,
    // so it is held as it came; only of more than three times what the longest key needs the middle
    // goes, which no key reaches from either end.
    void keep_printed(std::string_view line) {
        const auto far = reach();
        line_ = is_blank(line) ? line_ : 0;
        for (bool more = true; more;) {
            const auto part = line.substr(0, far);
            line.remove_prefix(part.size());
            more = !line.empty();
            printed_ += part;
            printed_ += more ? "" : "\n";
            line_ += part.size() + (more ? 0 : 1);
            if (line_ > kLogLineBytes + (3 * far) && drop_middle(far)) {
                line.remove_prefix(std::min(line.size(), line.find_first_of(" \t")));
            }
        }
        keep_end(printed_, "", printed_max() + far);
    }

    // Of the last line_ bytes of printed_, all but what is shown of a line with `far` behind it,
    // and `far` at the end: not from within a key, as a line that is short once its keys are marked
    // is shown from there on, too. A mark stands for it where a key begins in front of it, else a
    // blank: a key of a known shape is one only where a word starts. Such a key may be of any
    // length: one that starts in front of the end and has none yet goes with it. Then true: what
    // comes is a part of it up to a blank.
    bool drop_middle(std::size_t far) {
        const auto from = printed_.size() - line_;
        const auto text = std::string_view(printed_).substr(from);
        const auto found = secrets_in(text);
        const auto front = kLogLineBytes + far;
        const auto back = text.size() - far;
        const bool goes_on = found.open && found.open_from < back;
        const auto begin = std::min(found.in_front(front), goes_on ? found.open_from : front);
        auto end = goes_on ? text.size() : found.behind(back);
        if (end > back && !goes_on) {
            // Keys that overlap, as those in a row of one letter do, are one span, and it may go on
            // in what comes: what is left starts with a whole one.
            const auto left = secrets_in(text.substr(back)).spans;
            end = left.empty() ? end : std::min(end, back + left.front().begin);
        }
        const auto first = simd::utf8_floor(text, begin);
        const auto dropped = simd::utf8_floor(text, end) - first;
        const auto instead = goes_on || begin < front ? config::kRedacted : std::string_view(" ");
        printed_.replace(from + first, dropped, instead);
        line_ += instead.size();
        line_ -= dropped;
        return goes_on;
    }

    // So much of printed_ has the last lines in it, whatever stands between them.
    [[nodiscard]] std::size_t printed_max() const {
        return kLastWords * (kLogLineBytes + 3 * reach());
    }

    struct Pending {
        asio::steady_timer timer;
        std::optional<std::expected<json::value, RpcError>> result;
    };

    struct Line {
        std::string text;
        std::int64_t request_id = 0; // 0: a notification or a reply
    };

    enum class Withdrawn : std::uint8_t { unsent, writing, sent };

    // Takes an expired request back out of the outbox. The line being written lives in
    // in_flight_, outside the outbox, so erasing a queued line never moves the buffer
    // async_write is reading; every line still in the outbox has not reached the pipe yet.
    Withdrawn withdraw(std::int64_t id) {
        if (in_flight_ && in_flight_->request_id == id) {
            return Withdrawn::writing;
        }
        const auto it = std::ranges::find(outbox_, id, &Line::request_id);
        if (it == outbox_.end()) {
            return Withdrawn::sent;
        }
        outbox_.erase(it);
        return Withdrawn::unsent;
    }

    // What is left until `by`, at most `most`.
    static std::chrono::milliseconds until(Clock::time_point by, std::chrono::milliseconds most) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(by - Clock::now());
        return std::clamp(left, std::chrono::milliseconds(0), most);
    }

    // Waits up to exit_wait for the server to exit by itself (then true), a third of the time there
    // is when close_by_ is nearer, then runs the kill ladder on what is left of its session.
    // Bounded either way.
    static asio::awaitable<bool> reap(std::shared_ptr<StdioTransport> self) {
        auto exited = std::make_shared<bool>(false);
        const auto wait =
            std::min(self->options_.exit_wait, until(self->close_by_, std::chrono::hours(1)) / 3);
        auto timer = std::make_shared<asio::steady_timer>(self->ex_, wait);
        self->exit_timer_ = timer;
        asio::co_spawn(self->ex_, await_exit(self, exited, timer), asio::detached);
        if (!*exited) { // else it was gone before, and nothing is left that ends the wait
            (void)co_await timer->async_wait(asio::as_tuple(asio::use_awaitable));
        }
        if (self->exit_timer_ == timer) { // else it is close()'s, which came while ended() waited
            self->exit_timer_.reset();
        }
        const bool by_itself = *exited;
        if (!by_itself || !self->child_->gone()) {
            (void)co_await self->child_->kill_tree(
                until(self->close_by_, self->options_.kill_grace));
        }
        co_return by_itself;
    }

    // The server ended, or is of no more use (`what`). It is gone within a bounded time, so
    // reconnects never pile up live servers, and its calls end then: they say how it went.
    static asio::awaitable<void> ended(std::shared_ptr<StdioTransport> self, std::string what) {
        if (!self->alive_) {
            co_return;
        }
        self->alive_ = false;
        self->ending_ = true;
        self->dead_reason_ = std::move(what);
        const bool by_itself = co_await reap(self);
        if (const auto code = self->child_->exit_code(); by_itself && code) {
            self->dead_reason_ = std::format("server exited ({})", *code);
        }
        // Why it ended may still be in its pipes: their readers are not done as it is. Whoever
        // holds them after drain_wait is not the server.
        if (self->reading_ > 0) {
            self->all_read_.expires_after(until(self->close_by_, self->options_.drain_wait));
            (void)co_await self->all_read_.async_wait(asio::as_tuple(asio::use_awaitable));
        }
        self->close_pipes();
        if (self->reading_ > 0) { // for a last line without its break: they end now
            self->all_read_.expires_at(Clock::time_point::max());
            (void)co_await self->all_read_.async_wait(asio::as_tuple(asio::use_awaitable));
        }
        self->ending_ = false;
        self->fail_all(self->diagnostics());
    }

    // The process lol started is the server: once it is gone the server has ended, also while
    // another one that it left holds its pipes, whose end the readers wait for.
    static asio::awaitable<void> watch(std::shared_ptr<StdioTransport> self) {
        try {
            (void)co_await self->child_->wait();
        } catch (const boost::system::system_error&) {
            co_return; // the io_context is going away; the Child destructor kills
        }
        co_await ended(self, "server exited");
    }

    void close_stdin() {
        boost::system::error_code ignored; // our end: nothing to report
        if (auto* in = child_->in()) {
            in->close(ignored);
        }
    }

    // Ends whoever reads or writes one of them.
    void close_pipes() {
        close_stdin();
        boost::system::error_code ignored;
        child_->out().close(ignored);
        if (auto* err = child_->err()) {
            err->close(ignored);
        }
    }

    // It ended, and how it went is not known yet: whoever asks meanwhile is told then.
    [[nodiscard]] bool telling() const { return ending_ && !closed_; }

    void read_to_the_end() {
        if (--reading_ == 0) {
            all_read_.cancel();
        }
    }

    void enqueue(std::string line, std::int64_t request_id = 0) {
        line.push_back('\n');
        outbox_.push_back(Line{.text = std::move(line), .request_id = request_id});
        if (!writing_) {
            writing_ = true;
            asio::co_spawn(ex_, write_loop(shared_from_this()), asio::detached);
        }
    }

    static asio::awaitable<void> await_exit(std::shared_ptr<StdioTransport> self,
                                            std::shared_ptr<bool> exited,
                                            std::shared_ptr<asio::steady_timer> timer) {
        try {
            (void)co_await self->child_->wait();
        } catch (const boost::system::system_error&) {
            co_return; // the io_context is going away; the Child destructor kills
        }
        *exited = true;
        timer->cancel();
    }

    static asio::awaitable<void> write_loop(std::shared_ptr<StdioTransport> self) {
        while (!self->outbox_.empty()) {
            auto* in = self->child_->in();
            if (in == nullptr || !in->is_open()) {
                self->outbox_.clear();
                break;
            }
            // Owned here until the write completes: the outbox may change under it meanwhile.
            const auto& line = self->in_flight_.emplace(std::move(self->outbox_.front()));
            self->outbox_.pop_front();
            auto awaited = co_await asio::async_write(
                *in, asio::buffer(line.text), asio::as_tuple(asio::use_awaitable));
            auto& [ec, n] = awaited;
            self->in_flight_.reset();
            if (ec) {
                self->outbox_.clear();
                self->writing_ = false;
                co_await ended(self, std::format("write to the server failed: {}", ec.message()));
                co_return;
            }
        }
        self->writing_ = false;
    }

    static asio::awaitable<void> read_loop(std::shared_ptr<StdioTransport> self) {
        std::array<char, kReadChunk> buf{};
        for (;;) {
            auto awaited = co_await self->child_->out().async_read_some(
                asio::buffer(buf), asio::as_tuple(asio::use_awaitable));
            auto& [ec, n] = awaited;
            if (n > 0) {
                auto framed =
                    self->framer_.feed(std::string_view(buf.data(), n),
                                       [&self](std::string_view line) { self->handle_line(line); });
                if (!framed) {
                    self->read_to_the_end();
                    self->die(framed.error());
                    if (!self->closed_) {
                        (void)co_await self->child_->kill_tree(self->options_.kill_grace);
                    }
                    co_return;
                }
            }
            if (ec) {
                break;
            }
        }
        if (const auto line = self->framer_.rest(); !line.empty() && !self->closed_) {
            self->handle_line(line);
        }
        self->read_to_the_end();
        co_await ended(self, "the server closed its stdout");
    }

    static asio::awaitable<void> drain_stderr(std::shared_ptr<StdioTransport> self) {
        std::array<char, 4096> buf{};
        auto* err = self->child_->err();
        if (err == nullptr) {
            self->read_to_the_end();
            co_return;
        }
        for (;;) {
            auto awaited = co_await err->async_read_some(asio::buffer(buf),
                                                         asio::as_tuple(asio::use_awaitable));
            auto& [ec, n] = awaited;
            keep_end(
                self->stderr_tail_, std::string_view(buf.data(), n), kStderrTail + self->reach());
            if (ec) {
                self->read_to_the_end();
                co_return;
            }
        }
    }

    void handle_line(std::string_view line) {
        if (is_blank(line)) {
            keep_printed(line);
            return;
        }
        const auto v = parse_json(line);
        const auto* batch = v ? v->if_array() : nullptr; // of protocol 2025-03-26
        if (batch != nullptr) {
            bool is_message = false;
            for (const auto& one : *batch) {
                is_message = handle_message(one) || is_message;
            }
            if (!is_message) {
                keep_printed(line);
            }
        } else if (!v && v.error() == json::error::too_deep) {
            if (const auto id = id_of_deep(line)) {
                settle(*id,
                       std::unexpected(RpcError{.kind = RpcError::Kind::transport,
                                                .message = std::string(kTooDeep)}));
            }
        } else if (!v || !handle_message(*v)) {
            // Servers print banners and logs to stdout; skipping beats killing a working server.
            keep_printed(line);
        }
    }

    // false: no JSON-RPC message.
    bool handle_message(const json::value& v) {
        auto in = classify(v);
        if (!in) {
            auto bad = bad_reply(v);
            if (bad) {
                settle(bad->id,
                       std::unexpected(RpcError{.kind = RpcError::Kind::transport,
                                                .message = "the server's reply is malformed: " +
                                                           bad->message}));
            }
            return bad.has_value();
        }
        switch (in->kind) {
        case Incoming::Kind::response:
            if (in->error) {
                settle(in->id, std::unexpected(std::move(*in->error)));
            } else {
                settle(in->id, std::move(in->result));
            }
            break;
        case Incoming::Kind::notification:
            if (on_notification_) {
                on_notification_(in->method, in->params);
            }
            break;
        case Incoming::Kind::request:
            enqueue(json::serialize(reply_to(*in)));
            break;
        }
        return true;
    }

    // Ends the request `id` names. Nobody waits for one that timed out; a server that could not
    // read a request knows no id, so its parse error is the only waiting call's.
    void settle(const json::value& id, std::expected<json::value, RpcError> answer) {
        constexpr std::int64_t kParseError = -32700;
        auto it = pending_.end();
        if (const auto n = id_of(id)) {
            it = pending_.find(*n);
        } else if (id.is_null() && !answer && answer.error().code == kParseError &&
                   pending_.size() == 1) {
            it = pending_.begin();
        }
        if (it == pending_.end()) {
            if (auto strange = strange_answer(id, next_id_ - 1); !strange.empty()) {
                strange_ = std::move(strange); // the right one may follow yet
            }
            return;
        }
        if (!answer) {
            const auto& said = answer.error().message;
            answer.error().message = config::Scrubber::without(said, secrets_in(said));
        }
        it->second->result = std::move(answer);
        it->second->timer.cancel();
    }

    void die(std::string reason) {
        if (!alive_) {
            return;
        }
        alive_ = false;
        dead_reason_ = std::move(reason);
        fail_all(dead_reason_);
    }

    void fail_all(const std::string& why) {
        for (auto& [id, p] : pending_) {
            if (!p->result) {
                p->result =
                    std::unexpected(RpcError{.kind = RpcError::Kind::transport, .message = why});
            }
            p->timer.cancel();
        }
    }

    asio::any_io_executor ex_;
    std::unique_ptr<Child> child_;
    std::string name_;
    asio::steady_timer all_read_; // ended() waits on it for the readers
    StdioOptions options_;
    config::Scrubber own_; // knows the server's credentials
    LineFramer framer_;
    std::map<std::int64_t, Pending*> pending_;
    std::int64_t next_id_ = 1;
    std::string strange_; // strange_answer() since a call was last alone
    std::deque<Line> outbox_;
    std::optional<Line> in_flight_; // the line async_write is reading now
    bool writing_ = false;
    bool alive_ = true;
    bool closed_ = false;
    Clock::time_point close_by_ = Clock::time_point::max();
    std::shared_ptr<asio::steady_timer> exit_timer_; // while a voluntary exit is waited for
    bool ending_ = false;                            // in ended(): its last words are not all read
    int reading_ = 2; // of its stdout and stderr, those not read to their end
    std::string dead_reason_;
    std::string stderr_tail_; // the end of it (last_words)
    std::string printed_;     // the same of its stdout's lines that are no message (keep_printed)
    std::size_t line_ = 0;    // the end of that: its last line, and the blank ones behind it
    NotificationFn on_notification_;
};

// What start_stdio hands out. The readers and watch() hold the transport itself; dropping the last
// handle kills the server and closes its pipes (bounded, blocking, the destructor path), which ends
// all three, which frees the transport. Without it an idle server would outlive every owner.
class StdioHandle final : public Transport {
public:
    explicit StdioHandle(std::shared_ptr<StdioTransport> inner) : inner_(std::move(inner)) {}

    StdioHandle(const StdioHandle&) = delete;
    StdioHandle& operator=(const StdioHandle&) = delete;
    StdioHandle(StdioHandle&&) = delete;
    StdioHandle& operator=(StdioHandle&&) = delete;

    ~StdioHandle() override { inner_->kill_now(Clock::time_point::max()); }

    asio::awaitable<std::expected<json::value, RpcError>>
    request(std::string method, json::value params, Clock::time_point deadline) override {
        co_return co_await inner_->request(std::move(method), std::move(params), deadline);
    }

    asio::awaitable<std::expected<void, RpcError>>
    notify(std::string method, json::value params, Clock::time_point deadline) override {
        co_return co_await inner_->notify(std::move(method), std::move(params), deadline);
    }

    void on_notification(NotificationFn fn) override { inner_->on_notification(std::move(fn)); }

    asio::awaitable<void> close(Clock::time_point by) override { co_await inner_->close(by); }

    void ask_to_stop() noexcept override { inner_->ask_to_stop(); }

    void kill_now(Clock::time_point by) noexcept override { inner_->kill_now(by); }

    bool alive() const override { return inner_->alive(); }

    std::string diagnostics() const override { return inner_->diagnostics(); }

private:
    std::shared_ptr<StdioTransport> inner_;
};

} // namespace

std::vector<std::string> server_environment(const ServerConfig& c, const EnvLookup& env) {
    std::vector<std::string> out;
    for (const auto name : kEnvFloor) {
        if (const auto v = env(name)) {
            out.push_back(std::format("{}={}", name, *v));
        }
    }
    for (const auto& [k, v] : c.env) {
        std::erase_if(out, [&k](const std::string& kv) { return kv.starts_with(k + "="); });
        out.push_back(std::format("{}={}", k, v));
    }
    return out;
}

std::expected<std::shared_ptr<Transport>, std::string>
start_stdio(const asio::any_io_executor& executor,
            const ServerConfig& config,
            const std::filesystem::path& cwd,
            StdioOptions options) {
    SpawnSpec spec;
    spec.argv.push_back(config.command);
    spec.argv.insert(spec.argv.end(), config.args.begin(), config.args.end());
    spec.cwd = config.cwd.empty() ? cwd : cwd / config.cwd;
    spec.env = server_environment(config, process_env());
    spec.stdin_pipe = true;
    spec.separate_stderr = true;
    spec.hooks = options.hooks;
    auto child = Child::spawn(executor, spec);
    if (!child) {
        return std::unexpected(child.error());
    }
    std::vector<std::string> credentials;
    for (const auto& [k, v] : config.env) {
        // A line break at its end, as `echo` writes it, is no letter of it.
        const auto end = v.find_last_not_of("\r\n");
        if (end != std::string::npos && end - v.find_first_not_of("\r\n") + 1 >= kMinSecret) {
            credentials.push_back(v);
        }
    }
    auto t = std::make_shared<StdioTransport>(
        executor, std::move(*child), config.name, options, credentials);
    t->begin();
    return std::shared_ptr<Transport>(std::make_shared<StdioHandle>(std::move(t)));
}

} // namespace lol::tools::mcp
