#pragma once
// In-process doubles for the agent layer: a scripted model, scripted tools, a scripted shell,
// a recording observer and a temp dir. No network, no global state.

#include "lol/agent/judge.hpp"
#include "lol/agent/ports.hpp"
#include "lol/provider/dialect.hpp"
#include "lol/provider/error.hpp"
#include "lol/provider/events.hpp"
#include "lol/provider/request.hpp"
#include "lol/tools/state.hpp"

#include "support/fake_key.hpp"
#include "support/strict_wire.hpp"
#include "support/temp_dir.hpp"
#include <sys/wait.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <boost/json.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace lol::agent::test {

namespace asio = boost::asio;
namespace fs = std::filesystem;
using lol::test::fake_keys;
using lol::test::holds_part_of_key;
using lol::test::holds_part_of_pem;
using lol::test::keys_from;
using lol::test::kFakeKey;
using lol::test::kPemBegin;
using lol::test::pem_body;
using lol::test::plain_lines;
using provider::Message;
using provider::Messages;

// ---- message builders ------------------------------------------------------------------------

inline provider::ToolCall call(std::string id, std::string name, boost::json::object args) {
    return provider::ToolCall{std::move(id), std::move(name), std::move(args)};
}

inline Message say(std::string text) {
    Message m;
    m.role = provider::Role::assistant;
    m.parts.emplace_back(provider::Text{std::move(text)});
    return m;
}

// For a strict fake judge: does the evidence's command ledger (not the final message, which may
// claim anything) hold exactly this entry, e.g. "[main] sh test.sh → exit 0"?
inline bool ledger_has(std::string_view prompt, std::string_view entry) {
    constexpr std::string_view kHead = "Commands run this session";
    // The quoted report's lines start with "> ", so the first line-start "Diff vs" ends the real
    // ledger; status.yml, the rest and the report come after it.
    const auto end = prompt.find("\nDiff vs");
    if (end == std::string_view::npos) {
        return false;
    }
    const auto from = prompt.rfind(kHead, end);
    if (from == std::string_view::npos) {
        return false;
    }
    auto section = prompt.substr(from, end + 1 - from); // keeps the last entry's newline
    // A row is `- #<n> <entry>`: the call's number is no part of what it says.
    while (!section.empty()) {
        auto row = section.substr(0, section.find('\n'));
        section.remove_prefix(std::min(section.size(), row.size() + 1));
        if (!row.starts_with("- ")) {
            continue;
        }
        row.remove_prefix(2);
        if (row.starts_with('#')) {
            row.remove_prefix(std::min(row.size(), row.find(' ') + 1));
        }
        if (row == entry) {
            return true;
        }
    }
    return false;
}

// `git status --porcelain -z` output: each field NUL-terminated.
inline std::string porcelain_z(std::initializer_list<std::string_view> fields) {
    std::string out;
    for (auto f : fields) {
        out += f;
        out += '\0';
    }
    return out;
}

inline Message calls(std::vector<provider::ToolCall> cs, std::string text = {}) {
    Message m;
    m.role = provider::Role::assistant;
    if (!text.empty()) {
        m.parts.emplace_back(provider::Text{std::move(text)});
    }
    for (auto& c : cs) {
        m.parts.emplace_back(std::move(c));
    }
    m.stop = provider::StopReason::tool_use; // as providers report a reply that calls tools
    return m;
}

// A provider failure as slice 05 reports it: a non-2xx (status != 0) or a transport error.
inline provider::Error fake_error(int status, std::string body) {
    provider::Error e;
    e.kind = status == 0 ? provider::ErrorKind::transport : provider::ErrorKind::http;
    e.status = status;
    e.body = std::move(body);
    return e;
}

// ---- scripted model --------------------------------------------------------------------------

struct Recorded {
    std::string model;
    std::string system;
    Messages messages; // shared with the request: shows if the loop ever changed one it sent
    std::vector<std::string> tools;
    bool wait_out_outages = true;
    std::optional<std::chrono::minutes> longest_park{};
    std::string session_secret{};
    bool cache = true;
    std::string agent{};
    std::int64_t max_tokens = 0;
    provider::Reasoning reasoning = provider::Reasoning::off;
    bool reasoning_chosen = false;
    std::string system_tail{};
    bool keep_warm = false;
};

// The text the model was just told: the last message's text and tool results.
inline std::string last_text(const Messages& messages) {
    if (messages.empty()) {
        return {};
    }
    std::string out;
    for (const auto& p : messages.back().parts) {
        if (const auto* t = std::get_if<provider::Text>(&p)) {
            out += t->text;
        } else if (const auto* r = std::get_if<provider::ToolResult>(&p)) {
            out += r->content;
            out += '\n';
        }
    }
    return out;
}

inline std::string last_text(const provider::Request& req) {
    return last_text(req.messages);
}

inline std::string last_text(const Recorded& rec) {
    return last_text(rec.messages);
}

inline std::string all_text(const Messages& messages) {
    std::string out;
    for (const auto& m : messages) {
        for (const auto& p : m.parts) {
            if (const auto* t = std::get_if<provider::Text>(&p)) {
                out += t->text;
                out += '\n';
            } else if (const auto* r = std::get_if<provider::ToolResult>(&p)) {
                out += r->content;
                out += '\n';
            }
        }
    }
    return out;
}

// The refusal a strict vendor gives this request, encoded as Anthropic's wire sends it (the
// strictest of the three dialects; tests/support/strict_wire.hpp). Thinking of an unnamed
// provider is replayed, as a test's assistant messages name none.
inline std::optional<::lol::test::strict::Refusal> strict_refusal(const provider::Request& req) {
    const provider::Endpoint endpoint{
        .name = "", .base_url = "http://127.0.0.1", .dialect = provider::Dialect::anthropic};
    return ::lol::test::strict::check(::lol::test::strict::Wire::anthropic,
                                      provider::encode_anthropic(endpoint, req).body);
}

// Answers each request from a responder (chosen by request content) or the next queued step.
// A step may hang until cancelled, to test Esc. Strict: a request the vendor would refuse gets
// its 400 (strict_refusal, or a reply longer than the model's limit) and leaves the queue as it
// was.
class FakeProvider final : public Model {
public:
    using Reply = std::expected<Message, provider::Error>;
    using Responder = std::function<Reply(const provider::Request&)>;

    void push(Message m) { push(Reply(std::move(m))); }

    void push(Reply r) {
        std::scoped_lock lock(mu_);
        queue_.push_back(Step{std::move(r), false, {}});
    }

    void push_hang() {
        std::scoped_lock lock(mu_);
        queue_.push_back(Step{Reply(Message{}), true, {}});
    }

    void push_delay(Message m, std::chrono::milliseconds delay) {
        std::scoped_lock lock(mu_);
        queue_.push_back(Step{Reply(std::move(m)), false, delay});
    }

    // Used when the queue is empty: for agents that run in parallel, where order is not fixed.
    void respond(Responder r) {
        std::scoped_lock lock(mu_);
        responder_ = std::move(r);
    }

    std::vector<Recorded> requests() const {
        std::scoped_lock lock(mu_);
        return requests_;
    }

    std::size_t pending() const {
        std::scoped_lock lock(mu_);
        return queue_.size();
    }

    asio::awaitable<Reply> stream(const provider::Request& req,
                                  provider::EventSink& sink) override {
        Step step;
        {
            std::scoped_lock lock(mu_);
            Recorded rec{.model = req.model,
                         .system = req.system,
                         .messages = req.messages,
                         .tools = {},
                         .wait_out_outages = req.wait_out_outages,
                         .longest_park = req.longest_park,
                         .session_secret = req.session_secret,
                         .cache = req.cache,
                         .agent = req.agent,
                         .max_tokens = req.max_tokens,
                         .reasoning = req.reasoning,
                         .reasoning_chosen = req.reasoning_chosen};
            for (const auto& t : req.tools) {
                rec.tools.push_back(t.name);
            }
            rec.system_tail = req.system_tail;
            rec.keep_warm = req.keep_warm;
            requests_.push_back(std::move(rec));
            if (req.keep_warm) { // no step of the script
                Message read;
                read.usage.cache_read = warm_reads;
                co_return read;
            }
            if (auto refusal = strict_refusal(req)) {
                step.reply = std::unexpected(fake_error(refusal->status, std::move(refusal->body)));
            } else if (const auto most = limits_of(req.model).max_output;
                       most > 0 && req.max_tokens > most) {
                step.reply = std::unexpected(fake_error(
                    400,
                    std::format("max_tokens: {} > {}, which is the maximum allowed number of "
                                "output tokens for {}",
                                req.max_tokens,
                                most,
                                req.model)));
            } else if (!queue_.empty()) {
                step = std::move(queue_.front());
                queue_.pop_front();
            } else if (responder_) {
                step.reply = responder_(req);
            } else {
                step.reply = std::unexpected(fake_error(0, "fake provider: script ran out"));
            }
        }
        if (step.hang || step.delay.count() > 0) {
            asio::steady_timer timer(co_await asio::this_coro::executor);
            timer.expires_after(step.hang ? std::chrono::hours(1) : step.delay);
            co_await timer.async_wait(asio::use_awaitable); // throws when cancelled: Esc
        }
        if (step.reply) {
            for (const auto& p : step.reply->parts) {
                if (const auto* t = std::get_if<provider::Text>(&p)) {
                    sink.on_event(provider::TextDelta{t->text});
                }
            }
            step.reply->usage.in = static_cast<std::int64_t>(all_text(req.messages).size() / 4);
            step.reply->usage.out = 10;
        }
        co_return step.reply;
    }

    std::int64_t warm_reads = 0; // what Request::keep_warm is told it read; 0 = it cannot be kept
    ModelLimits known;           // what limits() answers, for every model
    std::map<std::string, ModelLimits, std::less<>> known_of; // but these

    asio::awaitable<ModelLimits> limits(std::string model) override { co_return limits_of(model); }

private:
    [[nodiscard]] ModelLimits limits_of(std::string_view model) const {
        const auto it = known_of.find(model);
        return it == known_of.end() ? known : it->second;
    }

    struct Step {
        Reply reply;
        bool hang = false;
        std::chrono::milliseconds delay{0};
    };

    mutable std::mutex mu_;
    std::deque<Step> queue_;
    Responder responder_;
    std::vector<Recorded> requests_;
};

// ---- scripted tools --------------------------------------------------------------------------

class FakeTools final : public Toolbox {
public:
    using Handler =
        std::function<provider::ToolResult(const provider::ToolCall&, const CallContext&)>;

    void add(std::string name,
             Handler h,
             bool parallel = false,
             std::chrono::milliseconds delay = std::chrono::milliseconds{0}) {
        tools_[name] = Entry{std::move(h), parallel, delay};
    }

    std::map<std::string, boost::json::object> schemas{}; // of a tool; else any object
    std::shared_ptr<tools::Reminders> news{}; // what background work reports, when a test has any

    // `from` runs as `to`, as the executor's name repair does (`Edit`, `str_replace` → `edit`).
    void alias(std::string from, std::string to) { aliases_[std::move(from)] = std::move(to); }

    std::function<void(std::string_view)> on_step{}; // begin_step, when a test watches it
    std::atomic<std::int64_t> last_window{0};        // the window the last call came with
    // Of a tool's calls, how long each stood in a queue (CallOutcome::waited).
    std::map<std::string, std::chrono::steady_clock::duration, std::less<>> waited{};

    asio::awaitable<void> begin_step(std::string_view agent) override {
        if (on_step) {
            on_step(agent);
        }
        co_return;
    }

    std::vector<std::filesystem::path> forgotten{}; // forget_reads, in order

    void forget_reads(std::string_view /*agent*/,
                      std::span<const std::filesystem::path> paths) override {
        std::scoped_lock lock(mu_);
        forgotten.insert(forgotten.end(), paths.begin(), paths.end());
    }

    std::vector<std::string> gone{}; // forget_shown: `<agent> <call>`, in order

    void forget_shown(std::string_view agent, std::span<const std::string> calls) override {
        std::scoped_lock lock(mu_);
        for (const auto& call : calls) {
            gone.push_back(std::format("{} {}", agent, call));
        }
    }

    std::function<std::string()> files{}; // files_now; unset: nobody can tell

    asio::awaitable<std::string> files_now(std::string_view /*agent*/,
                                           std::filesystem::path /*start*/,
                                           std::string /*since*/) override {
        if (!files) {
            co_return std::string{};
        }
        // As the real one, which asks git on the pool: the calls beside this one go on meanwhile.
        co_await asio::post(co_await asio::this_coro::executor, asio::use_awaitable);
        co_return files();
    }

    std::shared_ptr<tools::Reminders> reminders(std::string_view /*agent*/) override {
        return news;
    }

    std::vector<provider::ToolDef> defs() const override {
        std::vector<provider::ToolDef> out;
        for (const auto& [name, e] : tools_) {
            const auto schema = schemas.find(name);
            out.push_back(provider::ToolDef{name,
                                            "fake " + name,
                                            schema != schemas.end()
                                                ? schema->second
                                                : boost::json::object{{"type", "object"}}});
        }
        return out;
    }

    bool parallel_safe(const provider::ToolCall& call) const override {
        auto it = tools_.find(call.name);
        return it != tools_.end() && it->second.parallel;
    }

    asio::awaitable<CallOutcome> call(const provider::ToolCall& c,
                                      const CallContext& ctx) override {
        last_window = ctx.window;
        const auto alias = aliases_.find(c.name);
        const std::string ran = alias == aliases_.end() ? c.name : alias->second;
        auto it = tools_.find(ran);
        if (it == tools_.end()) {
            co_return CallOutcome{provider::ToolResult{c.id, "unknown tool " + c.name, true}, true};
        }
        auto now = ++in_flight_;
        for (auto prev = max_in_flight_.load();
             now > prev && !max_in_flight_.compare_exchange_weak(prev, now);) {
        }
        {
            std::scoped_lock lock(mu_);
            log_.push_back(
                std::format("{}:{}:{}", ctx.agent, c.name, boost::json::serialize(c.args)));
        }
        if (it->second.delay.count() > 0) {
            asio::steady_timer timer(co_await asio::this_coro::executor);
            timer.expires_after(it->second.delay);
            auto awaited = co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
            auto& [ec] = awaited;
            if (ec) {
                --in_flight_;
                co_return CallOutcome{provider::ToolResult{c.id, "cancelled", true}};
            }
        }
        auto r = it->second.handler(c, ctx);
        --in_flight_;
        const auto queued = waited.find(ran);
        co_return CallOutcome{.result = std::move(r),
                              .tool = ran,
                              .waited = queued == waited.end()
                                            ? std::chrono::steady_clock::duration{}
                                            : queued->second};
    }

    void begin_turn(std::string_view agent) override {
        std::scoped_lock lock(mu_);
        ++turns_[std::string(agent)];
    }

    int turns(std::string_view agent) const {
        std::scoped_lock lock(mu_);
        auto it = turns_.find(agent);
        return it == turns_.end() ? 0 : it->second;
    }

    int max_in_flight() const { return max_in_flight_; }

    std::vector<std::string> log() const {
        std::scoped_lock lock(mu_);
        return log_;
    }

private:
    struct Entry {
        Handler handler;
        bool parallel = false;
        std::chrono::milliseconds delay{0};
    };

    std::map<std::string, Entry, std::less<>> tools_;
    std::map<std::string, std::string, std::less<>> aliases_;
    std::atomic<int> in_flight_{0};
    std::atomic<int> max_in_flight_{0};
    std::map<std::string, int, std::less<>> turns_; // per agent, as the app's toolbox keeps it
    mutable std::mutex mu_;
    std::vector<std::string> log_;
};

inline provider::ToolResult ok(const provider::ToolCall& c, std::string text) {
    return provider::ToolResult{c.id, std::move(text), false};
}

// ---- scripted shell --------------------------------------------------------------------------

// Answers by longest matching command prefix; records every command. Unscripted → exit 127.
// `git diff …` stands for the same with the option that keeps it off the user's index, too.
class FakeShell final : public Shell {
public:
    void on(std::string prefix, int exit_code, std::string output) {
        std::scoped_lock lock(mu_);
        answers_[std::move(prefix)] = ShellResult{exit_code, std::move(output)};
    }

    void fail(std::string prefix, std::string error) {
        std::scoped_lock lock(mu_);
        errors_[std::move(prefix)] = std::move(error);
    }

    std::vector<std::string> commands() const {
        std::scoped_lock lock(mu_);
        return commands_;
    }

    asio::awaitable<std::expected<ShellResult, std::string>> run(std::string command,
                                                                 fs::path /*cwd*/) override {
        std::scoped_lock lock(mu_);
        commands_.push_back(command);
        constexpr std::string_view kNoRefresh = "git -c diff.autoRefreshIndex=false ";
        if (command.starts_with(kNoRefresh)) {
            command.replace(0, kNoRefresh.size(), "git ");
        }
        for (const auto& [prefix, err] : errors_) {
            if (command.starts_with(prefix)) {
                co_return std::unexpected(err);
            }
        }
        const ShellResult* best = nullptr;
        std::size_t best_len = 0;
        for (const auto& [prefix, r] : answers_) {
            if (command.starts_with(prefix) && prefix.size() >= best_len) {
                best = &r;
                best_len = prefix.size();
            }
        }
        co_return best != nullptr ? *best
                                  : ShellResult{127, "fake shell: not scripted: " + command};
    }

private:
    mutable std::mutex mu_;
    std::map<std::string, ShellResult> answers_;
    std::map<std::string, std::string> errors_;
    std::vector<std::string> commands_;
};

// Runs `sh -c` for real inside a temp dir: hermetic (no network), used by the e2e test.
inline ShellResult run_sh(const fs::path& cwd, const std::string& command) {
    auto full = std::format("cd '{}' && {{ {} ; }} 2>&1", cwd.string(), command);
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> pipe(::popen(full.c_str(), "r"), ::pclose);
    std::string out;
    if (!pipe) {
        return ShellResult{127, "popen failed"};
    }
    std::array<char, 4096> buf{};
    while (auto n = std::fread(buf.data(), 1, buf.size(), pipe.get())) {
        out.append(buf.data(), n);
    }
    int status = ::pclose(pipe.release());
    return ShellResult{WIFEXITED(status) ? WEXITSTATUS(status) : 128, out};
}

class RealShell final : public Shell {
public:
    asio::awaitable<std::expected<ShellResult, std::string>> run(std::string command,
                                                                 fs::path cwd) override {
        co_return run_sh(cwd, command);
    }
};

// ---- observer --------------------------------------------------------------------------------

class RecordingObserver final : public Observer {
public:
    std::vector<std::string> notices;

    void on_notice(std::string_view text) override {
        std::scoped_lock lock(mu_);
        notices.emplace_back(text);
    }

    void on_text(std::string_view agent, std::string_view delta) override {
        add(std::format("text {} {}", agent, delta));
    }

    void on_tool(std::string_view agent, const provider::ToolCall& c) override {
        add(std::format("tool {} {}", agent, c.name));
    }

    void on_agent(std::string_view name,
                  std::string_view role,
                  AgentPhase state,
                  std::string_view model,
                  const std::vector<std::string>& /*files*/) override {
        add(std::format(
            "agent {} {} {} {}", name, role, state == AgentPhase::start ? "start" : "done", model));
    }

    void on_judging(std::string_view /*model*/) override { add("judging"); }

    void on_ask(std::string_view agent, std::string_view model) override {
        add(std::format("ask {} {}", agent, model));
    }

    void on_judge(const Verdict& v) override {
        add(std::format("judge {}", v.met ? "met" : "not_met"));
    }

    void on_mail(std::string_view from, std::string_view to, std::string_view text) override {
        add(std::format("✉ {} → {}: {}", from, to, text));
    }

    void on_compact(std::string_view agent, std::int64_t before, std::int64_t after) override {
        add(std::format("compact {} {} {}", agent, before, after));
    }

    void on_wait(std::string_view provider,
                 std::chrono::system_clock::time_point /*since*/,
                 std::string_view why) override {
        add(std::format("wait {} {}", provider, why));
    }

    void on_wait_over(std::string_view provider, bool answered) override {
        add(std::format("over {} {}", provider, answered ? 1 : 0));
    }

    void on_restart(std::string_view agent) override { add(std::format("restart {}", agent)); }

    std::vector<std::string> events() const {
        std::scoped_lock lock(mu_);
        return events_;
    }

    bool saw(std::string_view prefix) const {
        std::scoped_lock lock(mu_);
        for (const auto& e : events_) {
            if (e.starts_with(prefix)) {
                return true;
            }
        }
        return false;
    }

private:
    void add(std::string e) {
        std::scoped_lock lock(mu_);
        events_.push_back(std::move(e));
    }

    mutable std::mutex mu_;
    std::vector<std::string> events_;
};

// ---- temp dir --------------------------------------------------------------------------------

// The shared temp dir plus file helpers; the path is canonical because the agent canonicalises
// the roots it discovers.
class TempDir {
public:
    TempDir() : path_(fs::canonical(dir_.path())) {}

    const fs::path& path() const { return path_; }

    // Writes `content` at `rel`, creating parent dirs.
    fs::path write(const fs::path& rel, std::string_view content) const {
        auto p = path_ / rel;
        fs::create_directories(p.parent_path());
        std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(std::fopen(p.c_str(), "wb"), std::fclose);
        REQUIRE(f);
        REQUIRE(std::fwrite(content.data(), 1, content.size(), f.get()) == content.size());
        return p;
    }

    std::string read(const fs::path& rel) const {
        std::ifstream in(path_ / rel, std::ios::binary);
        REQUIRE(in);
        std::ostringstream out;
        out << in.rdbuf();
        return std::move(out).str();
    }

private:
    lol::test::TempDir dir_;
    fs::path path_;
};

// ---- running coroutines ----------------------------------------------------------------------

// Runs `make()`'s awaitable to completion on a fresh io_context driven by `threads` threads.
template <typename Make>
auto run_async(Make make, int threads = 1) {
    asio::io_context io;
    auto fut = asio::co_spawn(io, make(io.get_executor()), asio::use_future);
    std::vector<std::thread> pool;
    for (int i = 1; i < threads; ++i) {
        pool.emplace_back([&io] { io.run(); });
    }
    io.run();
    for (auto& t : pool) {
        t.join();
    }
    return fut.get();
}

// Runs a capture-free coroutine `fn(args...)`: a capturing coroutine lambda would keep its state
// in a closure the coroutine frame does not own. The args are the caller's and outlive the run.
template <typename Fn, typename... Args>
auto run_co(Fn fn, Args&... args) {
    return run_async([&](const auto&) { return fn(args...); });
}

} // namespace lol::agent::test
