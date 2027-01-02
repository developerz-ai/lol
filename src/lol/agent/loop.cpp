#include "lol/agent/loop.hpp"

#include "lol/agent/command_log.hpp"
#include "lol/agent/failover.hpp"
#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/repeat.hpp"
#include "lol/agent/toolset.hpp"
#include "lol/config/env.hpp"
#include "lol/config/scrub.hpp"
#include "lol/guards/guards.hpp"
#include "lol/os/places.hpp"
#include "lol/provider/catalog.hpp"
#include "lol/tools/executor.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/todo_list.hpp"
#include "lol/tools/workers.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <format>
#include <iterator>
#include <numeric>
#include <ranges>

namespace lol::agent {

namespace asio = boost::asio;

namespace {

std::chrono::system_clock::time_point wall_now(const Services& services) {
    return services.wall_now ? services.wall_now() : std::chrono::system_clock::now();
}

// Streams text deltas to the observer as they arrive; everything else is assembled by the
// provider into the returned message.
class ForwardSink final : public provider::EventSink {
public:
    ForwardSink(const Services& services, std::string_view agent)
        : services_(services), observer_(services.observer), agent_(agent) {}

    void on_event(const provider::StreamEvent& event) override {
        if (!std::holds_alternative<provider::ProviderError>(event) &&
            !std::exchange(answering_, true)) {
            began_ = wall_now(services_);
        }
        if (const auto* t = std::get_if<provider::TextDelta>(&event)) {
            shown_ += t->text;
            observer_.on_text(agent_, t->text);
        }
    }

    void on_restart() override {
        shown_.clear(); // void
        answering_ = false;
        observer_.on_restart(agent_);
    }

    [[nodiscard]] std::string& shown() { return shown_; }

    // When the last reply began: the vendor had read the request by then, however long the call
    // waited for it. Unset: none did.
    [[nodiscard]] std::optional<std::chrono::system_clock::time_point> began() const {
        return began_;
    }

private:
    const Services& services_;
    Observer& observer_;
    std::string_view agent_;
    std::string shown_; // of the reply under way
    bool answering_ = false;
    std::optional<std::chrono::system_clock::time_point> began_;
};

void canonical(const boost::json::value& v,
               std::pmr::string& out,
               std::pmr::memory_resource& arena);

void canonical(const boost::json::object& o,
               std::pmr::string& out,
               std::pmr::memory_resource& arena) {
    std::pmr::vector<const boost::json::key_value_pair*> items(&arena);
    for (const auto& kv : o) {
        items.push_back(&kv);
    }
    std::ranges::sort(items, {}, [](const auto* kv) { return kv->key(); });
    out += '{';
    for (const auto* kv : items) {
        out += boost::json::serialize(kv->key());
        out += ':';
        canonical(kv->value(), out, arena);
        out += ',';
    }
    out += '}';
}

void canonical(const boost::json::value& v,
               std::pmr::string& out,
               std::pmr::memory_resource& arena) {
    switch (v.kind()) {
    case boost::json::kind::object:
        canonical(v.get_object(), out, arena);
        break;
    case boost::json::kind::array:
        out += '[';
        for (const auto& item : v.get_array()) {
            canonical(item, out, arena);
            out += ',';
        }
        out += ']';
        break;
    default:
        out += boost::json::serialize(v);
        break;
    }
}

// Read-only calls of one step that run at once: one per core, at most 8, as the blocking pool's
// crews (tools/workers.hpp) size themselves.
std::size_t parallel_calls() {
    return tools::crew_helpers() + 1;
}

std::string safe_name(std::string_view name) {
    std::string out(name);
    std::ranges::replace_if(
        out,
        [](char c) { return !(std::isalnum(static_cast<unsigned char>(c)) || c == '-'); },
        '_');
    return out;
}

std::string describe(const std::exception& e) {
    return e.what();
}

std::string describe(const std::exception_ptr& ep) {
    try {
        std::rethrow_exception(ep);
    } catch (const std::exception& e) {
        return e.what();
    } catch (...) {
        return "an exception of unknown type";
    }
}

// The last whole lines of `text` that fit in `max` bytes; empty when not even one does.
std::string line_tail(std::string_view text,
                      std::size_t shown,
                      std::size_t max,
                      const config::Scrubber* known) {
    if (text.size() - shown <= max) {
        return std::string(text.substr(shown));
    }
    const auto end = text.find('\n', text.size() - max); // of the line that is only there in part
    if (end == std::string_view::npos) {
        return {};
    }
    // Cut last: a key may start in the line that is left out, and nobody knows it by the rest.
    return config::last_lines(text, text.size() - (end + 1), known).text;
}

std::size_t line_count(std::string_view text) {
    return static_cast<std::size_t>(std::ranges::count(text, '\n')) + (text.empty() ? 0 : 1);
}

// How providers answer a picture sent to a model that takes none. A 404 is also a model that is
// gone or away for a moment, so that one has to name pictures.
bool may_refuse_images(const provider::Error& error) {
    if (error.status == 404) {
        const auto names = [](std::string_view text) {
            return std::ranges::any_of(
                std::array{"image", "Image", "vision", "Vision", "multimodal", "modalit"},
                [&](std::string_view word) { return text.contains(word); });
        };
        return names(error.body) || names(error.message);
    }
    return error.status == 400 || error.status == 415 || error.status == 422;
}

// The provider refused a picture itself (too big, a bad format), not pictures as such: it names
// one. 400/413/422 whose words say image.
bool names_an_image(const provider::Error& error) {
    if (error.status != 400 && error.status != 413 && error.status != 422) {
        return false;
    }
    const auto names = [](std::string_view text) {
        return text.contains("image") || text.contains("Image");
    };
    return names(error.body) || names(error.message);
}

// The pictures the provider refused become a note with its words: those of the message holding
// the picture it named by place (Error::image), else of the newest message that has any. Never
// a valid newer picture for an older bad one.
bool drop_refused_images(provider::Messages& history, const provider::Error& error) {
    const auto note = std::format("[image left out: the provider refused it ({}). Make it "
                                  "smaller (crop, scale) and read it again.]",
                                  provider::describe(error));
    if (error.image) {
        std::size_t seen = 0;
        for (std::size_t i = 0; i < history.size(); ++i) {
            seen +=
                static_cast<std::size_t>(std::ranges::count_if(history[i].parts, [](const auto& p) {
                    return std::holds_alternative<provider::Image>(p);
                }));
            if (seen > *error.image) {
                return drop_images(history, i, note);
            }
        }
    }
    for (auto i = history.size(); i-- > 0;) {
        if (drop_images(history, i, note)) {
            return true;
        }
    }
    return false;
}

// The history as it was, put back unless the change is kept: an Esc throws through a summary, and
// what the vendor has cached is the history without the cuts made for it.
class PutBack {
public:
    explicit PutBack(provider::Messages& history) : history_(history), was_(history) {}

    PutBack(const PutBack&) = delete;
    PutBack& operator=(const PutBack&) = delete;
    PutBack(PutBack&&) = delete;
    PutBack& operator=(PutBack&&) = delete;

    ~PutBack() {
        if (!kept_) {
            std::swap(history_, was_);
        }
    }

    void keep() { kept_ = true; }

private:
    provider::Messages& history_;
    provider::Messages was_;
    bool kept_ = false;
};

// The end of a background command that a SIGTERM or a Ctrl-C stopped (tools/tasks.cpp), so not by
// lol, which says so: the agent did it, a server after its last test.
bool tells_of_a_stop(std::string_view reminder) {
    const auto line = first_line(reminder, reminder.size());
    return line.starts_with("<lol-reminder>task ") && !line.contains(" [killed by lol: ") &&
           (line.contains(" exited=143 (") || line.contains(" exited=130 ("));
}

// How long Claude's marks last unless they are asked to last an hour.
constexpr std::chrono::minutes kShortCache{5};

// How long a subagent waits for a quota: main waits for it meanwhile.
constexpr std::chrono::hours kLongestPark{1};

constexpr std::string_view kNoImages =
    "[image left out: this model cannot see images. Pick one that can (/model), or read it with "
    "a tool that describes it.]";

constexpr std::string_view kTooManyBytes =
    "[image left out: the request had grown larger than the provider takes. To see it, look at it "
    "again, a large one smaller (crop, scale).]";

provider::ToolResult error_result(const std::string& call_id, std::string text) {
    return provider::ToolResult{call_id, std::move(text), true};
}

// The tool that ran the call: its repaired name (`Edit`, `str_replace` → `edit`) when the toolbox
// says it, else the name as called. Whatever keys on the kind of a call keys on this.
std::string_view ran_as(const provider::ToolCall& call, const CallOutcome& outcome) {
    return outcome.tool.empty() ? std::string_view(call.name) : std::string_view(outcome.tool);
}

// Text on the message a request ends with: the next tool result, or the user turn.
void tell(provider::Messages& history, const std::string& text) {
    if (history.empty() || history.back().role == provider::Role::assistant) {
        history.push_back(user_message(text));
    } else if (auto& last = history.edit(history.size() - 1); !append_to_last_result(last, text)) {
        last.parts.emplace_back(provider::Text{"\n\n" + text});
    }
}

} // namespace

std::uint64_t call_fingerprint(const provider::ToolCall& call, std::pmr::memory_resource& arena) {
    std::pmr::string text(&arena);
    text += call.name;
    text += '\x1f';
    canonical(call.args, text, arena);
    text += '\x1f';
    text += call.raw_args; // unparsed arguments: two different broken calls are two calls
    return fnv1a(text);
}

namespace {

// What follows a call of one of `defs` that `text` starts with as mere text, seen from models that
// call tools well otherwise: its arguments (`{"command": …}` and then the report), or the whole of
// it (`{"name": "bash", "arguments": {…}}`). Nothing ran. Arguments that the tool would not take
// are no call. It may still be an answer that shows a call: end_turn() asks.
std::optional<std::string_view> after_written_call(std::string_view text,
                                                   const std::vector<provider::ToolDef>& defs) {
    const auto from = text.find_first_not_of(" \t\r\n");
    if (from == text.npos || text[from] != '{') {
        return std::nullopt;
    }
    text.remove_prefix(from);
    boost::json::stream_parser parser;
    boost::system::error_code ec;
    const auto size = parser.write_some(text.data(), text.size(), ec);
    if (ec || !parser.done()) {
        return std::nullopt;
    }
    const auto value = parser.release();
    const auto& o = value.get_object(); // it began with a brace
    const auto rest = text.substr(std::min(text.find_first_not_of(" \t\r\n", size), text.size()));
    const auto* name = o.if_contains("name");
    const auto* args =
        o.contains("arguments") ? o.if_contains("arguments") : o.if_contains("parameters");
    const bool named = name != nullptr && name->is_string() && args != nullptr;
    boost::json::value parsed;
    if (named && args->is_string()) { // as OpenAI's API carries them
        parsed = boost::json::parse(args->get_string(), ec);
        args = &parsed;
    }
    const auto* given = named ? args->if_object() : &o;
    if (given == nullptr || (!named && rest.empty())) {
        return std::nullopt;
    }
    const bool written = std::ranges::any_of(defs, [&](const auto& def) {
        if (named && std::string_view(name->get_string()) != def.name) {
            return false;
        }
        const auto* known = def.schema.if_contains("properties");
        const auto* needed = def.schema.if_contains("required");
        const bool lists = needed != nullptr && needed->is_array() && !needed->get_array().empty();
        const bool enough =
            lists ? std::ranges::all_of(needed->get_array(),
                                        [&](const auto& k) {
                                            return k.is_string() && given->contains(k.get_string());
                                        })
                  : named || (def.name == "task" &&
                              (given->contains("prompt") || given->contains("stop"))); // either
        return enough && known != nullptr && known->is_object() &&
               std::ranges::all_of(
                   *given, [&](const auto& kv) { return known->get_object().contains(kv.key()); });
    });
    return written ? std::optional{rest} : std::nullopt;
}

// `git status`, `git diff --stat | tail`: how the tree stands, and nothing else.
bool only_looks(const provider::ToolCall& call) {
    static constexpr std::array<std::string_view, 6> kLooks{
        "status", "diff", "log", "show", "ls-files", "rev-parse"};
    static constexpr std::array<std::string_view, 8> kBeside{
        "cd", "echo", "head", "tail", "wc", "grep", "sort", "cat"};
    const auto* command = call.args.if_contains("command");
    if (call.name != "bash" || command == nullptr || !command->is_string()) {
        return false;
    }
    bool looks = false;
    for (const auto& words : guards::command_words(std::string(command->get_string()))) {
        if (words.empty() || std::ranges::contains(kBeside, std::string_view(words.front()))) {
            continue;
        }
        std::size_t sub = 1; // `git -C dir --no-pager diff`
        while (sub < words.size() && words[sub].starts_with('-')) {
            sub += words[sub] == "-C" || words[sub] == "-c" ? 2U : 1U;
        }
        if (words.front() != "git" || sub >= words.size() ||
            !std::ranges::contains(kLooks, std::string_view(words[sub]))) {
            return false;
        }
        looks = true;
    }
    return looks;
}

} // namespace

std::int64_t reply_room(const ModelLimits& limits, std::int64_t wanted) {
    if (limits.max_output > 0) {
        wanted = std::min(wanted, limits.max_output);
    }
    return limits.window > 0 ? std::min(wanted, limits.window / 4) : wanted;
}

namespace {

// Who can bring that model back; Cause::provider: nobody has to.
Failure::Cause who_cures(const provider::Error& error) {
    if (error.kind == provider::ErrorKind::trust || error.kind == provider::ErrorKind::unset) {
        return Failure::Cause::machine;
    }
    return error.kind == provider::ErrorKind::key || error.status == 401 || error.status == 403 ||
                   provider::out_of_credit(error)
               ? Failure::Cause::human
               : Failure::Cause::provider;
}

} // namespace

Failure failure_of(const provider::Error& error, std::string_view what) {
    Failure out{.message = std::string(what) + provider::describe(error)};
    if (provider::refuses_content(error)) {
        out.cause = Failure::Cause::content;
        return out;
    }
    out.cause = error.only_this ? Failure::Cause::content : who_cures(error);
    if (out.cause != Failure::Cause::human &&
        (error.only_this || provider::fails_for_good(error))) {
        // That one will not answer. One of the others that a person can bring back would, wherever
        // the list has it; a key that this lol can read anew before what takes a new lol.
        for (const auto cure : {Failure::Cause::machine, Failure::Cause::human}) {
            if (std::ranges::contains(error.no_help, cure, who_cures)) {
                out.cause = cure;
            }
        }
    }
    return out;
}

struct Agent::Alarm {
    boost::asio::strand<boost::asio::any_io_executor> strand;
    asio::steady_timer timer;

    explicit Alarm(const boost::asio::strand<boost::asio::any_io_executor>& s)
        : strand(s), timer(s, asio::steady_timer::time_point::max()) {}

    // Any thread. On the strand, where wait_for_news() looks and then sleeps without a gap: a
    // post it has not seen always cancels the sleep after it began.
    static void ring(const std::shared_ptr<Alarm>& alarm) {
        asio::post(alarm->strand, [alarm] { alarm->timer.cancel(); });
    }
};

Agent::Agent(asio::any_io_executor executor, AgentSpec spec, Services services)
    : strand_(asio::make_strand(executor))
    , alarm_(std::make_shared<Alarm>(strand_))
    , spec_(std::move(spec))
    , rules_(spec_.instructions)
    , services_(std::move(services)) {
    // Weak: the mailbox and the reminders outlive this agent.
    auto ring = [weak = std::weak_ptr(alarm_)] {
        if (const auto alarm = weak.lock()) {
            Alarm::ring(alarm);
        }
    };
    if (const auto reminders = services_.tools.reminders(spec_.name)) {
        started_from_ = reminders->mark();
        reminders->on_push(ring);
    }
    if (services_.inbox) {
        services_.inbox->on_post(ring);
    }
}

std::string_view Agent::model() const {
    if (spec_.models.empty()) {
        return {};
    }
    return spec_.models[std::min(model_index_, spec_.models.size() - 1)];
}

void Agent::use_models(std::vector<std::string> models) {
    spec_.models = std::move(models);
    model_index_ = 0;
    malformed_streak_ = 0;
}

std::shared_ptr<asio::cancellation_signal> Agent::signal() const {
    std::scoped_lock lock(cancel_mu_);
    return cancel_signal_;
}

void Agent::clear_cancel() {
    std::scoped_lock lock(cancel_mu_);
    cancel_signal_ = std::make_shared<asio::cancellation_signal>();
    cancelled_ = false;
}

void Agent::cancel() {
    std::shared_ptr<asio::cancellation_signal> sig;
    {
        // One lock with clear_cancel: the flag and the signal it fires always belong together.
        std::scoped_lock lock(cancel_mu_);
        cancelled_ = true;
        sig = cancel_signal_;
    }
    asio::post(strand_, [sig, alarm = alarm_] {
        sig->emit(asio::cancellation_type::terminal);
        alarm->timer.cancel();
    });
    for (const auto& listener : cancel_listeners_) {
        listener();
    }
}

std::vector<std::string> Agent::collect_mail(std::vector<std::string>* from_user) {
    std::vector<std::string> out;
    std::vector<Mail> taken;
    {
        const std::scoped_lock lock(cancel_mu_); // an Esc comes before this or after it
        if (services_.inbox && !cancelled_) {
            taken = services_.inbox->drain();
        }
    }
    proof_moved_ = proof_moved_ || !taken.empty(); // an agent's report may be of a check it ran
    for (auto& mail : taken) {
        (from_user != nullptr && mail.from == "user" ? *from_user : out)
            .push_back(render_mail(mail));
        if (mail.from == "user") {
            if (!mail.note) { // a `!cmd`'s output does not win over the goal
                if (user_lines_.size() == kUserLinesKept) {
                    user_lines_.erase(user_lines_.begin());
                }
                user_lines_.push_back(mail.text);
            }
            repeats_.clear(); // they may have asked for just that
            seen_results_.clear();
            unsent_.push_back(std::move(mail));
        }
    }
    return out;
}

std::vector<std::string> Agent::collect_news() {
    auto news = collect_mail();
    if (const auto reminders = services_.tools.reminders(spec_.name); reminders && !cancelled_) {
        for (const auto& text : reminders->drain()) {
            news.push_back(std::format("<lol-reminder>{}</lol-reminder>", text));
        }
    }
    return news;
}

asio::awaitable<std::vector<std::string>>
Agent::wait_for_news(Hold hold,
                     Since since,
                     std::chrono::steady_clock::time_point until,
                     std::function<void()> waits) {
    const auto reminders = services_.tools.reminders(spec_.name);
    const auto first = since == Since::run ? started_from_ : 0;
    std::optional<std::chrono::steady_clock::time_point> tell_at; // that the run waits for a merge
    bool told = false;

    for (;;) {
        const auto merged = reminders ? reminders->merged(first) : std::nullopt;
        // Counted before the look: what ends in between has posted by then.
        const auto agents = services_.inbox ? services_.inbox->expected() : 0;
        const auto tasks =
            reminders && hold != Hold::agents
                ? reminders->expected(first,
                                      hold == Hold::all      ? tools::Reminders::Work::any
                                      : hold == Hold::merged ? tools::Reminders::Work::merged
                                                             : tools::Reminders::Work::that_ends)
                : 0;
        auto news = collect_news();
        if (!news.empty() || cancelled_ || agents + tasks == 0 ||
            std::chrono::steady_clock::now() >= until) {
            co_return news;
        }
        // Nobody rings when the time of what a merge started is over.
        auto look_at = merged ? std::min(until, merged->until) : until;
        if (hold == Hold::merged && merged && agents == 0 && !told) {
            const auto at = std::chrono::steady_clock::now();
            tell_at = tell_at.value_or(at + spec_.quiet_wait);
            if (at < *tell_at) {
                look_at = std::min(look_at, *tell_at);
            } else {
                told = true;
                services_.observer.on_notice(std::format(
                    "waiting for {}, {} min at most",
                    merged->what,
                    std::chrono::ceil<std::chrono::minutes>(merged->until - at).count()));
                if (waits) {
                    waits();
                }
            }
        }
        alarm_->timer.expires_at(look_at);
        const auto from = now();
        if (hold == Hold::merged && agents == 0) { // mostly green, and then the run is over
            (void)co_await alarm_->timer.async_wait(asio::as_tuple(asio::use_awaitable));
        } else {
            // The alarm first, and no coroutine of its own: one that starts later misses a ring.
            (void)co_await asio::experimental::make_parallel_group(
                alarm_->timer.async_wait(asio::deferred),
                asio::co_spawn(strand_, keep_warm(), asio::deferred))
                .async_wait(asio::experimental::wait_for_one(),
                            asio::as_tuple(asio::use_awaitable));
        }
        if (agents == 0) { // an agent at work is the run at work
            held_ += now() - from;
        }
    }
}

bool Agent::awaits(Since since) const {
    const auto reminders = services_.tools.reminders(spec_.name);
    return (services_.inbox && services_.inbox->expected() > 0) ||
           (reminders && reminders->expected(since == Since::run ? started_from_ : 0,
                                             tools::Reminders::Work::any) > 0);
}

asio::awaitable<bool> Agent::landed(std::function<void()> waits) {
    // Without a merge this is no wait: what came since the turn ended is the next turn's.
    const auto reminders = services_.tools.reminders(spec_.name);
    if (!reminders || !reminders->had_merged(started_from_) ||
        (reminders->empty() && !reminders->merged(started_from_))) {
        co_return false;
    }
    co_return co_await asio::co_spawn(strand_, take_landed(std::move(waits)), asio::use_awaitable);
}

asio::awaitable<std::expected<void, Failure>> Agent::compact_now() {
    take_tools();
    co_return co_await maybe_compact(Why::user);
}

std::int64_t Agent::window() const {
    return limits_.window > 0 ? limits_.window : spec_.window;
}

std::chrono::steady_clock::time_point Agent::now() const {
    return services_.now ? services_.now() : std::chrono::steady_clock::now();
}

bool Agent::cache_cold() const {
    if (!sent_at_ || sent_model_ != model()) {
        return true;
    }
    const auto age = wall_now(services_) - *sent_at_;
    return age < age.zero() || age > cache_life(history_); // before: a clock that was set back
}

asio::awaitable<void> Agent::keep_warm() {
    asio::steady_timer timer(strand_);
    bool warm = context_tokens() >= kWarmFrom;
    while (warm && sent_at_ && !cache_cold() && cache_life(history_) <= kShortCache &&
           warmed_ < kWarmPerWait && warmed_in_all_ < kWarmInAll) {
        timer.expires_after(
            spec_.warm_every -
            std::chrono::duration_cast<std::chrono::milliseconds>(wall_now(services_) - *sent_at_));
        co_await timer.async_wait(asio::use_awaitable);
        // Gone by now (the machine was asleep), it would be written anew for nobody.
        warm = !cache_cold();
        if (warm) {
            warm = co_await warm_once();
        }
    }
    timer.expires_at(asio::steady_timer::time_point::max());
    co_await timer.async_wait(asio::use_awaitable);
}

asio::awaitable<bool> Agent::warm_once() {
    auto req = request_shape();
    req.keep_warm = true;
    req.wait_out_outages = false;
    req.messages = history_; // as it was sent: without the reply, and what came after it
    bool reply = false;
    while (!req.messages.empty() && !reply) {
        reply = req.messages.back().role == provider::Role::assistant;
        req.messages.pop_back();
    }
    const auto from = wall_now(services_);
    try {
        provider::NullSink sink;
        const auto read = co_await services_.model.stream(req, sink);
        if (!read || read->usage.cache_read == 0) {
            co_return false;
        }
    } catch (const std::exception&) { // an Esc, or what was waited for is there
        co_return false;
    }
    sent_at_ = from;
    ++warmed_;
    ++warmed_in_all_;
    co_return true;
}

std::int64_t Agent::wanted_reply() const {
    const std::int64_t most = spec_.max_tokens;
    return reply_limit_ > 0 ? std::min(most, reply_limit_) : most;
}

provider::Request Agent::request_shape() const {
    provider::Request req;
    req.model = std::string(model());
    req.system = spec_.system;
    req.system_tail = spec_.system_tail;
    req.tools = tools_;
    req.max_tokens = reply_room(limits_, wanted_reply());
    req.agent = spec_.name;
    if (spec_.role != "main") {
        req.longest_park = kLongestPark;
    }
    if (spec_.thinking) {
        req.reasoning = *spec_.thinking;
        req.reasoning_chosen = true;
    }
    req.session_secret = spec_.session;
    return req;
}

void Agent::take_tools() {
    tools_ = services_.tools.defs();
    opens_batches_ = std::ranges::contains(tools_, "batch", &provider::ToolDef::name);
    std::string text = spec_.system;
    text += '\x1f';
    text += spec_.system_tail;
    for (const auto& d : tools_) {
        text += '\x1f';
        text += d.name;
        text += '\x1f';
        text += d.description;
        text += '\x1f';
        text += boost::json::serialize(d.schema);
    }
    prefix_tokens_ = static_cast<std::int64_t>(text.size() / 4);
    const auto prefix = fnv1a(text);
    if (std::exchange(prefix_, prefix) != prefix) {
        // Some thinking holds only behind the system prompt and tools it was made after, and so
        // does what the vendor has cached.
        (void)strip_thinking_from(history_, 0);
        sent_at_.reset();
    }
}

std::optional<std::int64_t> Agent::threshold() const {
    return compact_threshold(
        spec_.compact, window(), reply_room(limits_, spec_.max_tokens), limits_.dear_from);
}

std::int64_t Agent::room() const {
    return limits_.dear_from > 0 ? std::min(window(), limits_.dear_from) : window();
}

std::size_t Agent::step_budget() const {
    return tools::step_cap_bytes(static_cast<std::size_t>(std::max<std::int64_t>(room(), 0)));
}

asio::awaitable<Pins> Agent::gather_pins() {
    auto pins = services_.pins ? services_.pins() : Pins{};
    pins.user_lines = user_lines_;
    if (services_.progress != nullptr) {
        co_await services_.progress->fill(pins);
    }
    co_return pins;
}

std::int64_t Agent::context_tokens() const {
    const auto counted = estimate_tokens(history_);
    return has_reading(history_) ? counted
                                 : static_cast<std::int64_t>(
                                       static_cast<double>(counted + prefix_tokens_) * density_);
}

asio::awaitable<std::expected<void, Failure>> Agent::maybe_compact(Why why) {
    limits_ = co_await services_.model.limits(std::string(model()));
    auto before = context_tokens();
    const auto window = this->window();
    const auto threshold = this->threshold();
    // Relative to where it compacts (the window itself when that is off).
    const auto point = threshold.value_or(window);
    const auto fits = [&](std::int64_t reply) { return before + reply + window / 20 < window; };
    const auto reply = reply_room(limits_, spec_.max_tokens);
    // As the vendor has it cached: what a summary reads costs a tenth while nothing in it moved.
    // A summary is shorter than the reply that the threshold keeps room for.
    provider::Messages as_sent;
    if (services_.compactor != nullptr &&
        (why == Why::user || (why == Why::due && threshold && before >= *threshold)) &&
        fits(std::min<std::int64_t>(reply, provider::Request{}.max_tokens)) && !cache_cold()) {
        as_sent = history_;
    }
    const auto elide_stale = [this](std::int64_t least) {
        std::pmr::monotonic_buffer_resource arena(&pool_);
        return elide_superseded_reads(history_, least, arena) > 0;
    };
    // Early and in batches (a twentieth of the window at least), and only when the cached prefix is
    // cold anyway: a rewrite of a warm one costs more than it saves for a long time.
    if (why == Why::due && before * 100 >= point * kEarlyElidePercent && cache_cold()) {
        const auto was = history_;
        if (elide_stale(std::max<std::int64_t>(window / 20, 1))) {
            before = context_tokens();
            forget_gone(was);
        }
    }
    const auto growth = before - settled_;
    const bool grown =
        settled_ == 0 ||
        (fits(reply) ? growth * 2 >= settled_ : growth * 100 >= point * kCompactGrowthPercent);
    if (why == Why::due && (!threshold || before < *threshold || !grown)) {
        co_return std::expected<void, Failure>{};
    }
    if (why == Why::user && services_.compactor == nullptr) {
        // Refused before anything changes: a failed /compact leaves the transcript as it was.
        co_return std::unexpected(
            Failure{.message = "no compact model configured: cannot summarise"});
    }
    density_ = has_reading(history_) ? token_density(history_, prefix_tokens_) : density_;
    // The history is written anew from here on, so all that can go goes.
    PutBack change(history_);
    const auto whole = history_; // shared, not copied: with what is elided next
    elide_stale(1);
    elide_old_tool_output(history_, elide_hard_ ? 1 : kElideAfterTurns, known());
    auto after = context_tokens();
    bool summarised = false;
    if (why != Why::due || (threshold && after * 100 >= *threshold * kElisionEnoughPercent)) {
        if (services_.compactor != nullptr) {
            const auto pins = co_await gather_pins();
            auto shape = request_shape();
            // What the prompt and the tools leave to the history, in bytes / 4; half of it each
            // time the window refuses once more. The kept tail takes half of that at most and the
            // summary a quarter, so in a small window both and the next steps fit.
            const auto room = std::max<std::int64_t>(
                                  static_cast<std::int64_t>(static_cast<double>(point) / density_) -
                                      prefix_tokens_,
                                  0) >>
                              std::max(overflows_ - 1, 0);
            shape.max_tokens =
                std::min(wanted_reply(), std::max<std::int64_t>(room / 4, kSummaryFloor));
            // What no request has carried to the model yet stays whole (up to a quarter of the
            // window): the summary is written by a model that has not seen it either.
            const auto keep =
                std::min(room / 2,
                         std::max(verbatim_budget(window),
                                  std::min(last_exchange_tokens(history_), window / 4)));
            auto done = co_await services_.compactor->summarise(history_,
                                                                shape,
                                                                pins,
                                                                keep,
                                                                failover_notice(services_.observer),
                                                                std::move(as_sent),
                                                                whole);
            if (!done) {
                if (why == Why::user || cancelled_) {
                    co_return std::unexpected(std::move(done.error()));
                }
                // Compaction never ends a run: the pins, the plan and git hold what is dropped.
                co_await services_.compactor->pin_without_summary(
                    history_, spec_.name, pins, keep, done.error().message, whole);
                services_.observer.on_notice(
                    std::format("{}: {}; kept the pins and the newest messages",
                                spec_.name,
                                done.error().message));
            }
            after = context_tokens();
            summarised = true;
        }
        // Still near the threshold: the next turns would compact again at once. Elide harder,
        // now and at the next threshold, so that elision alone may do then.
        elide_hard_ = threshold && after * 100 > *threshold * kAfterCompactPercent;
        if (elide_hard_) {
            elide_old_tool_output(history_, 1, known());
        }
    }
    // Here, before the new history stands: behind an Esc that came as the summary did, the await of
    // rewritten() itself would throw, and nobody would hear that the history is another one.
    co_await asio::this_coro::reset_cancellation_state(asio::disable_cancellation());
    change.keep();
    co_await rewritten(whole, before, summarised);
    co_return std::expected<void, Failure>{};
}

void Agent::forget_gone(const provider::Messages& was) {
    if (const auto gone = calls_gone(was, history_); !gone.empty()) {
        services_.tools.forget_shown(spec_.name, gone);
    }
}

asio::awaitable<void>
Agent::rewritten(const provider::Messages& was, std::int64_t before, bool summarised) {
    const auto after = context_tokens();
    forget_gone(was);
    if (summarised) {
        settled_ = after;
        settling_ = true;
        unsent_.clear();             // the summary's pins hold them: read, whatever an Esc does now
        spec_.instructions = rules_; // the next touch of a directory shows its rules again
        auto system = services_.system ? co_await services_.system() : std::string{};
        const bool other = !system.empty() && system != spec_.system;
        if (other) {
            spec_.system = std::move(system);
        }
        if (!spec_.next_tail.empty()) {
            spec_.system_tail = std::exchange(spec_.next_tail, {});
            take_tools(); // another prefix; the summary left no thinking that was bound to the old
        } else if (other) {
            take_tools();
        }
    }
    repeats_.clear(); // what those calls said may be gone from the history: asking again is no loop
    brought_.clear();
    seen_results_.clear();
    services_.observer.on_compact(spec_.name, before, after);
}

// Bound to Esc like the stream, and checked again: compaction may be what Esc hit.
asio::awaitable<std::optional<TurnEnd>> Agent::compact_for_request(Why why) {
    const auto sig = signal();
    std::expected<void, Failure> compacted;
    try {
        compacted =
            co_await asio::co_spawn(strand_,
                                    maybe_compact(why),
                                    asio::bind_cancellation_slot(sig->slot(), asio::use_awaitable));
    } catch (const std::exception& e) {
        compacted =
            std::unexpected(Failure{.message = std::format("compaction threw: {}", e.what())});
    }
    if (cancelled_) {
        co_return TurnEnd{TurnEnd::Status::cancelled, {}};
    }
    if (!compacted) {
        auto& why_not = compacted.error();
        co_return TurnEnd{TurnEnd::Status::failed, std::move(why_not.message), why_not.cause};
    }
    co_return std::nullopt;
}

asio::awaitable<void> Agent::begin_step() {
    co_await services_.tools.begin_step(spec_.name);
    std::vector<std::string> notes;
    if (const auto reminders = services_.tools.reminders(spec_.name); reminders && !cancelled_) {
        for (const auto& text : reminders->drain()) {
            notes.push_back(std::format("<lol-reminder>{}</lol-reminder>", text));
            proof_moved_ = true; // a suite in the background may have ended
        }
    }
    if (auto note = context_note()) {
        notes.push_back(std::move(*note));
    }
    if (auto note = cap_note()) {
        notes.push_back(std::move(*note));
    }
    if (auto note = co_await proven_note()) {
        notes.push_back(std::move(*note));
    }
    if (!notes.empty()) {
        tell(history_, join(notes, "\n"));
    }
}

asio::awaitable<void> Agent::hold_looks(std::span<const provider::ToolCall> calls) {
    constexpr int kFreeLooks = 2;
    if (std::ranges::any_of(calls, [](const auto& call) { // its own work, not the plan's status
            return is_edit_tool(call.name) && !string_arg(call, "path").contains("docs/plans/");
        })) {
        looks_ = 0;
    }
    if (!std::ranges::all_of(calls, only_looks) || ++looks_ <= kFreeLooks || !services_.inbox ||
        services_.inbox->expected() == 0 || !services_.inbox->empty() || cancelled_) {
        co_return;
    }
    if (const auto news = services_.tools.reminders(spec_.name); news && !news->empty()) {
        co_return;
    }
    // Before the look, so that it shows the tree as it then is. Whatever rings ends the wait.
    alarm_->timer.expires_after(spec_.look_hold);
    (void)co_await alarm_->timer.async_wait(asio::as_tuple(asio::use_awaitable));
}

std::optional<std::string> Agent::context_note() {
    const auto threshold = this->threshold();
    const auto point = threshold.value_or(window()); // where it compacts; off: where it is full
    const auto used = context_tokens();
    if (point <= 0 || used * 100 < point * kContextNotePercent) {
        context_noted_ = false; // below again (a compaction): the next crossing is told too
        return std::nullopt;
    }
    if (std::exchange(context_noted_, true)) {
        return std::nullopt;
    }
    return std::format(
        "<lol-reminder>context is at {} % of {} ({} of {} tokens). {} Keep tool output small "
        "(page reads, narrow greps), and keep the todo list current: it is pinned word for word, "
        "the conversation is not.</lol-reminder>",
        used * 100 / point,
        threshold ? "where it compacts" : "the window",
        used,
        point,
        threshold ? "A compaction comes soon and keeps the goal, the plan and the todo list."
                  : "/autocompact is off: when it is full, the run stops.");
}

std::optional<std::string> Agent::cap_note() {
    if (spec_.role != "main" || cap_noted_) {
        return std::nullopt;
    }
    std::string spent;
    if (const auto cap = services_.cap ? services_.cap() : std::nullopt) {
        const auto before = std::exchange(cap_left_, cap->left);
        step_cost_ = std::max(before.value_or(cap->left) - cap->left, step_cost_ / 2);
        if (before && cap->left <= std::max(cap->of * kCapReserve, kClosingSteps * step_cost_)) {
            spent = std::format("${:.2f} of the ${:.2f} that --max-cost allows is spent",
                                cap->of - cap->left,
                                cap->of);
        }
    }
    const auto left = spec_.max_turns - turns_ + 1; // with the one that begins
    if (spec_.max_turns > 0 && turns_ > 1 &&
        left <= std::max(static_cast<int>(spec_.max_turns * kCapReserve), kClosingSteps)) {
        spent = std::format("{} of the {} steps that --max-turns allows {} left",
                            left,
                            spec_.max_turns,
                            left == 1 ? "is" : "are");
    }
    if (spent.empty()) {
        return std::nullopt;
    }
    cap_noted_ = true;
    return std::format(
        "<lol-reminder>{}; there the run stops where it stands. Commit what is proven "
        "(if you may commit); the rest stays uncommitted or on its own branch. "
        "Report which. Start nothing new.</lol-reminder>",
        spent);
}

asio::awaitable<std::optional<std::string>> Agent::proven_note() {
    // One open item may be the commit itself; more of them, or an agent at work: not finished.
    if (!services_.proven || proven_told_ || !proof_moved_ || quiet_ < kQuietSteps ||
        open_items_ > 1 || cancelled_ || (services_.inbox && services_.inbox->expected() > 0)) {
        co_return std::nullopt;
    }
    proof_moved_ = false;
    bool proven = false;
    const auto sig = signal();
    try { // bound to Esc like the stream: it asks git, which may hang
        proven =
            co_await asio::co_spawn(strand_,
                                    services_.proven(),
                                    asio::bind_cancellation_slot(sig->slot(), asio::use_awaitable));
    } catch (const std::exception& e) {
        if (!cancelled_) {
            services_.observer.on_notice(
                std::format("lol: not known whether the work is proven: {}", e.what()));
        }
    }
    if (!proven || cancelled_) {
        co_return std::nullopt;
    }
    proven_told_ = true;
    co_return "<lol-reminder>Your checks pass on the files as they are, and no commit holds the "
              "work yet. If every part of the ask is done, commit now (unless the user wants no "
              "commit), and look further only at what the ask names. If a part is still open, go "
              "on with that part: what is proven needs no second proof.</lol-reminder>";
}

void Agent::note_work(std::string_view tool, const provider::ToolCall& call) {
    if (is_edit_tool(tool)) {
        quiet_ = 0;
        edited_ = true;
        proven_told_ = false;
        return;
    }
    const auto* items = tool == "todo" && edited_ ? call.args.if_contains("items") : nullptr;
    if (items == nullptr || !items->is_array()) {
        return;
    }
    open_items_ = 0;
    for (const auto& item : items->get_array()) {
        if (const auto* o = item.if_object()) {
            const auto status = tools::todo_item_of(*o).status;
            open_items_ +=
                status == tools::TodoStatus::pending || status == tools::TodoStatus::in_progress
                    ? 1
                    : 0;
        }
    }
}

asio::awaitable<void> Agent::hand_over() {
    if (services_.compactor == nullptr || spec_.compact.mode == CompactPolicy::Mode::off) {
        co_return; // nothing to do at a hand-over, so no need to ask git whether one is due
    }
    const auto brief = co_await services_.hand_over->due();
    const auto before = context_tokens();
    if (!brief || before < kHandOverTokens) {
        co_return;
    }
    auto pins = co_await gather_pins();
    pins.brief = *brief;
    const auto shape = request_shape();
    // Changes the history only once the whole summary is there.
    const auto density = has_reading(history_) ? token_density(history_, prefix_tokens_) : density_;
    const auto was = history_;
    auto done = co_await services_.compactor->summarise(
        history_, shape, pins, last_exchange_tokens(history_), failover_notice(services_.observer));
    if (done) {
        density_ = density;
        // As in maybe_compact(): the summary stands already.
        co_await asio::this_coro::reset_cancellation_state(asio::disable_cancellation());
        co_await rewritten(was, before, true);
    }
    services_.hand_over->done(before, std::move(done).transform([&] { return context_tokens(); }));
}

asio::awaitable<void> Agent::hand_over_bound() {
    const auto sig = signal();
    try {
        co_await asio::co_spawn(
            strand_, hand_over(), asio::bind_cancellation_slot(sig->slot(), asio::use_awaitable));
    } catch (const std::exception& e) {
        if (!cancelled_) {
            services_.hand_over->done(0, std::unexpected(Failure{.message = e.what()}));
        }
    }
}

void Agent::notice_changes() {
    const auto epoch = services_.commands != nullptr ? services_.commands->epoch() : 0;
    auto head = guards::head_stamp(services_.tools.cwd(spec_.name, services_.cwd));
    if (epoch != counted_at_epoch_ || head != counted_at_head_) {
        repeats_.clear();
        seen_results_.clear();
        counted_at_epoch_ = epoch;
        counted_at_head_ = std::move(head);
    }
}

namespace {

// Does the call say what it found, so that another answer is another situation? What starts
// something (`task`, a command in the background) names it anew each time.
bool finds(std::string_view tool, std::string_view result) {
    static constexpr std::array<std::string_view, 6> kFind{
        "read", "grep", "glob", "web", "pr", "mcp"};
    return tool == "bash" ? bash_exit_code(result).has_value() : std::ranges::contains(kFind, tool);
}

constexpr std::string_view kHowToWait =
    "If you wait for something outside, let one command do it, in the background, and its end is "
    "told to you: `until <it is there>; do sleep 30; done`. If not, what it says anew each time "
    "brings you no further: change approach.";

} // namespace

asio::awaitable<std::optional<provider::ToolResult>> Agent::guard(const provider::ToolCall& call) {
    std::pmr::monotonic_buffer_resource arena(&pool_);
    notice_changes();
    const auto fp = call_fingerprint(call, arena);
    auto count = ++repeats_[fp].count;
    auto runs = ++repeats_[fp].runs;
    if (const auto left = repeats_[fp].files; runs >= kLoopNote && left && !left->empty()) {
        const auto now = co_await services_.tools.files_now(spec_.name, services_.cwd, *left);
        // Once for one change: a call beside this one may have asked before it.
        if (!now.empty() && now != *left && repeats_[fp].files == left) {
            repeats_.clear();
            seen_results_.clear();
        }
        // The same calls beside this one are counted by now, too: it keeps its own place, or takes
        // the next one where the count started over meanwhile.
        if (repeats_[fp].count < count) {
            count = ++repeats_[fp].count;
        }
        if (repeats_[fp].runs < runs) {
            runs = ++repeats_[fp].runs;
        }
    }
    if (count < kLoopRefuse && runs >= kRunsRefuse) {
        --repeats_[fp].runs; // this one does not run
        co_return error_result(
            call.id,
            std::format(
                "refused: this exact call has run {} times, and no file changed in between. "
                "{}",
                runs - 1,
                kHowToWait));
    }
    if (count >= kLoopRefuse) {
        co_return error_result(
            call.id,
            std::format("refused: this exact {} call has run {} times with nothing changed in "
                        "between and nothing new in what it said. Change approach: restate the "
                        "problem, list your assumptions, test the weakest one, take a new route.",
                        call.name,
                        count));
    }
    co_return std::nullopt;
}

asio::awaitable<void> Agent::note_answer(const provider::ToolCall& call,
                                         const CallOutcome& outcome) {
    std::pmr::monotonic_buffer_resource arena(&pool_);
    const auto fp = call_fingerprint(call, arena);
    const auto& said = outcome.result.content;
    auto& repeat = repeats_[fp];
    if (finds(ran_as(call, outcome), said) &&
        repeat.said.insert(gist(said, call.id, config::process_env()("TMPDIR").value_or("")))
            .second) {
        repeat.count = 1;
    }
    if (repeat.runs < kLoopNote - 1 || (repeat.files && repeat.files->empty())) {
        co_return; // the next one runs whatever changed, or nobody can tell
    }
    try {
        auto files = co_await services_.tools.files_now(spec_.name, services_.cwd, {});
        repeats_[fp].files = std::move(files);
    } catch (const boost::system::system_error&) { // an Esc: the call ran all the same
        repeats_[fp].files.reset();
    }
}

std::string Agent::scrubbed(std::string_view text) const {
    return config::scrubbed(text, known());
}

void Agent::record_call(const provider::ToolCall& call,
                        const CallOutcome& outcome,
                        std::uint64_t started) {
    // The tool that ran, not the name as written: `Bash {command}` is a command with an exit code.
    const std::string tool(ran_as(call, outcome));
    const bool bash = tool == "bash";
    const auto* const keys = known();
    auto output = excerpt(tool, outcome.result.content, keys);
    if (outcome.image) {
        output += limits_.images == false ? "\n[the model cannot see pictures: not shown to it]"
                  : limits_.images        ? "\n[the picture itself was shown to the model]"
                                          : "\n[the picture was sent; whether the model can see "
                                            "pictures is not known]";
    }
    // `exit=0 (12 ms)`: the same result took another time.
    const std::string_view text = outcome.result.content;
    const auto timed = bash ? std::min(text.size(), text.find('\n')) : 0;
    const bool looked = tool == "read" || tool == "grep" || tool == "glob" || bash;
    const auto code = bash ? bash_exit_code(outcome.result.content) : std::nullopt;
    services_.commands->record(
        CommandRecord{.agent = spec_.name,
                      .command =
                          bash ? string_arg(call, "command") : boost::json::serialize(call.args),
                      .exit_code = code.value_or(outcome.result.is_error ? 1 : 0),
                      .epoch = started,
                      .of_tree = looked,
                      // A command that went to the background has no exit code yet.
                      .tool = bash && !code ? std::string("bash (no exit code)") : tool,
                      .output = std::move(output),
                      .result = fnv1a(text.substr(timed)),
                      .id = call.id},
        keys);
}

asio::awaitable<CallOutcome> Agent::run_one(const provider::ToolCall& call, std::size_t same_tool) {
    services_.observer.on_tool(spec_.name, call);
    CallOutcome outcome;
    // Not the model's mistake: the output limit ended its arguments, or lol did where they ran on
    // in blanks (both come as max_tokens). No repair, no count.
    const auto cut = [&] {
        return error_result(
            call.id,
            std::format(
                "your reply was cut inside this call after {} tokens, at the output limit "
                "or because it ran on in blanks: nothing ran. Send the call again; if it was "
                "long, in smaller pieces (write part of the file, then add the rest with "
                "edits).",
                cut_at_));
    };
    // Inside its arguments, or before they began: then it is the reply's last part, and a tool that
    // requires none would run without those it was meant to have.
    const auto was_cut = [&] {
        const auto* last = std::get_if<provider::ToolCall>(&history_.back().parts.back());
        return cut_at_ > 0 && (!call.raw_args.empty() ||
                               (last != nullptr && last->id == call.id && last->args.empty()));
    };
    if (was_cut()) {
        outcome.result = cut();
        dead_call(outcome.result.content);
    } else if (auto refused = co_await guard(call)) {
        outcome.result = std::move(*refused);
        dead_call(outcome.result.content);
    } else if (opens_batches_ && is_batch(call.name)) { // every batch that opens was: not this
        outcome.result =
            error_result(call.id, open_batch(call).error_or("batch: it opened and still ran"));
        outcome.malformed = true;
        dead_call(outcome.result.content);
    } else {
        // The tree a command checks is the one it started on: an edit landing while it runs
        // (another agent's) makes its result stale, not current.
        const auto started_epoch = services_.commands != nullptr ? services_.commands->epoch() : 0;
        outcome = co_await services_.tools.call(call,
                                                CallContext{.agent = spec_.name,
                                                            .cwd = services_.cwd,
                                                            .window = room(),
                                                            .same_tool = same_tool,
                                                            .inbox = services_.inbox});
        outcome.result.call_id = call.id;
        if (outcome.malformed) {
            dead_call(outcome.result.content);
        }
        if (services_.commands != nullptr) {
            record_call(call, outcome, started_epoch);
        }
        co_await note_answer(call, outcome);
        // A successful state-changing call starts a new situation at once: identical reads or
        // test runs after it, even later in the same reply, are not a loop.
        // Only a file change counts as one: a serial `bash true` changes nothing it can prove.
        if (!outcome.result.is_error && is_edit_tool(ran_as(call, outcome))) {
            // The tree changed now, not when the reply's calls are done: a test later in this
            // reply checks the edited tree and is current.
            if (services_.commands != nullptr && !into_scratch(call)) {
                services_.commands->note_change();
                counted_at_epoch_ = services_.commands->epoch(); // this edit's count stays
            }
            std::pmr::monotonic_buffer_resource arena(&pool_);
            const auto fp = call_fingerprint(call, arena);
            std::erase_if(repeats_, [fp](const auto& kv) { return kv.first != fp; });
            seen_results_.clear();
        }
    }
    services_.observer.on_tool_result(spec_.name, outcome.result);
    co_return outcome;
}

asio::awaitable<std::vector<CallOutcome>>
Agent::run_calls(const std::vector<const provider::ToolCall*>& calls,
                 std::span<const std::size_t> batch_of,
                 std::vector<Ran>& ran) {
    std::vector<CallOutcome> outcomes(calls.size());
    ran.assign(calls.size(), Ran::ran);
    // A batch whose edit or write failed runs nothing after it: batch → that call's number in it.
    std::map<std::size_t, std::size_t> failed;
    auto stopped = [&](std::size_t k) {
        return batch_of[k] != kNoBatch && failed.contains(batch_of[k]);
    };
    // Once a command let go for the user's line: why nothing that acts runs behind it.
    std::string let_go;
    auto number_in_batch = [&](std::size_t k) {
        return static_cast<std::size_t>(std::ranges::count(batch_of.first(k + 1), batch_of[k]));
    };
    auto cancelled_result = [](const provider::ToolCall& c) {
        return CallOutcome{error_result(c.id, "cancelled by the user (Esc)"), false};
    };
    // A tool coroutine that threw: Esc (operation_aborted) or a bug in the tool, said as such.
    auto aborted_result = [this, &cancelled_result](const provider::ToolCall& c,
                                                    const auto& error) {
        if (cancelled_) {
            return cancelled_result(c);
        }
        return CallOutcome{error_result(c.id, "tool failed inside lol: " + describe(error)), false};
    };
    // How many calls of each one's tool the reply holds: counted once, never per call.
    std::map<std::string_view, std::size_t> per_tool;
    for (const auto* c : calls) {
        ++per_tool[c->name];
    }
    auto same_tool = [&](std::size_t k) { return per_tool.at(calls[k]->name); };
    const auto sig = signal();
    std::size_t i = 0;
    while (i < calls.size()) {
        if (cancelled_) {
            outcomes[i] = cancelled_result(*calls[i]);
            ++i;
            continue;
        }
        if (stopped(i)) {
            outcomes[i] = skipped_in_batch(*calls[i], failed.at(batch_of[i]));
            ran[i] = Ran::skipped;
            ++i;
            continue;
        }
        // Written for after that command: a lint on half an install, an edit under a codemod.
        if (!let_go.empty() && !services_.tools.parallel_safe(*calls[i])) {
            outcomes[i].result = error_result(calls[i]->id, let_go);
            ran[i] = Ran::skipped;
            ++i;
            continue;
        }
        // A run of read-only calls goes out together, at most parallel_calls() of them at a time
        // (their disk work shares the blocking pool), plus any number bounded on their own (a
        // `task` waits on a model, and the hive holds it to its width); anything that writes runs
        // alone, in order, so a read after a write sees it.
        auto j = i + 1;
        if (services_.tools.parallel_safe(*calls[i])) {
            auto pooled = [&](std::size_t k) {
                return services_.tools.own_bound(*calls[k]) ? std::size_t{0} : std::size_t{1};
            };
            auto in_pool = pooled(i);
            while (j < calls.size() && services_.tools.parallel_safe(*calls[j]) && !stopped(j) &&
                   in_pool + pooled(j) <= parallel_calls()) {
                in_pool += pooled(j);
                ++j;
            }
        }
        if (j - i == 1) {
            try {
                outcomes[i] = co_await asio::co_spawn(
                    strand_,
                    run_one(*calls[i], same_tool(i)),
                    asio::bind_cancellation_slot(sig->slot(), asio::use_awaitable));
            } catch (const std::exception& e) {
                outcomes[i] = aborted_result(*calls[i], e);
            }
            // The batch's later calls were written expecting this change.
            if (batch_of[i] != kNoBatch && outcomes[i].result.is_error &&
                is_edit_tool(ran_as(*calls[i], outcomes[i]))) {
                failed.emplace(batch_of[i], number_in_batch(i));
            }
        } else {
            using Op =
                decltype(asio::co_spawn(strand_, run_one(*calls[i], same_tool(i)), asio::deferred));
            std::vector<Op> ops;
            ops.reserve(j - i);
            for (auto k = i; k < j; ++k) {
                ops.push_back(
                    asio::co_spawn(strand_, run_one(*calls[k], same_tool(k)), asio::deferred));
            }
            auto group =
                co_await asio::experimental::make_parallel_group(std::move(ops))
                    .async_wait(asio::experimental::wait_for_all(),
                                asio::bind_cancellation_slot(sig->slot(), asio::use_awaitable));
            auto& errors = std::get<1>(group);
            auto& results = std::get<2>(group);
            for (auto k = i; k < j; ++k) {
                outcomes[k] = errors[k - i] ? aborted_result(*calls[k], errors[k - i])
                                            : std::move(results[k - i]);
            }
        }
        for (; i < j; ++i) {
            if (outcomes[i].let_go) {
                let_go = std::format(
                    "not run: the command before it {}; read the user's line first",
                    outcomes[i].result.is_error ? "did not start" : "still runs in the background");
            }
        }
    }
    co_return outcomes;
}

bool Agent::note_seen(const provider::ToolCall& call,
                      const CallOutcome& outcome,
                      std::uint64_t fingerprint) {
    // `exit=0 (12 ms)`: the same result took another time.
    const std::string_view text = outcome.result.content;
    const bool bash = ran_as(call, outcome) == "bash";
    const auto body = bash ? text.substr(std::min(text.size(), text.find('\n'))) : text;
    std::string key(ran_as(call, outcome));
    key += '\x1f';
    key += body;
    if (body.empty()) { // `mkdir`, `cp`, `sed -i`: what works in silence is not the last one again
        key += std::format("{} {}", fingerprint, bash_exit_code(text).value_or(0));
    }
    if (seen_results_.size() >= kSeenResultsKept || seen_results_.insert(fnv1a(key)).second) {
        same_results_ = 0; // new, or past what is remembered: nothing to say
        return false;
    }
    // Polling with a moving argument, or reads in rotation: each call new, nothing it says new.
    return ++same_results_ == kSameResultsNote;
}

bool Agent::into_scratch(const provider::ToolCall& call) {
    const std::filesystem::path given = string_arg(call, "path");
    if (given.empty()) {
        return false; // a codemod, or an argument by another name: the tree
    }
    const auto cwd = services_.tools.cwd(spec_.name, services_.cwd);
    const auto path = (cwd / given).lexically_normal();
    const auto under = [](const std::filesystem::path& file, const std::filesystem::path& dir) {
        const auto rel = file.lexically_relative(dir);
        return !rel.empty() && *rel.begin() != "..";
    };
    const auto tmp = services_.scratch_dir.parent_path(); // <repo>/tmp/lol
    if (tmp.filename() == "tmp" && under(path, tmp)) {
        return true;
    }
    return !under(path, services_.cwd) && !under(path, cwd) &&
           (under(path, "/tmp") || under(path, os::kTmp) || path.native().contains("/scratchpad/"));
}

void Agent::dead_call(std::string_view told) {
    ++dead_in_step_;
    dead_why_ = first_line(scrubbed(told));
}

Body Agent::point_back(const provider::ToolCall& call,
                       CallOutcome& outcome,
                       std::uint64_t fingerprint,
                       bool asked_again) {
    auto& content = outcome.result.content;
    const auto tool = ran_as(call, outcome);
    const auto bytes = repeatable(tool, content);
    Body body{.call = fingerprint};
    if (bytes.size() < kRepeatMin || outcome.image || outcome.ends_run ||
        (outcome.result.is_error && tool != "bash")) {
        return body;
    }
    body.key = fnv1a(bytes, fingerprint);
    body.from = content.size() - bytes.size();
    body.size = bytes.size();
    if (asked_again) {
        pointed_.erase(fingerprint);
    } else if (const auto steps = brought_.steps_to(history_, call, tool, body.key, bytes)) {
        content.replace(body.from, body.size, repeat_line(body.size, *steps));
        body.line = true;
        pointed_.insert(fingerprint);
    }
    return body;
}

void Agent::point_within_step(std::span<Body> bodies,
                              std::span<CallOutcome> outcomes,
                              const std::vector<bool>& whole) {
    for (std::size_t i = 0; i < bodies.size(); ++i) {
        auto& body = bodies[i];
        if (body.key == 0 || body.line || !whole[i]) {
            continue;
        }
        auto& content = outcomes[i].result.content;
        // Every such call above brought these bytes, and the first of them shows them.
        std::optional<std::size_t> first;
        bool same = true;
        for (std::size_t k = 0; k < i && same; ++k) {
            if (bodies[k].call == body.call) {
                first = first.value_or(k);
                same = whole[k] && bodies[k].key == body.key;
            }
        }
        if (first && same && !bodies[*first].line &&
            bodies[*first].in(outcomes[*first].result.content) == body.in(content)) {
            content.replace(body.from, body.size, repeat_line(body.size, 0));
            body.line = true;
        } else {
            brought_.note(body, history_.size()); // the message these results become
        }
    }
}

void Agent::put_back_unsent() {
    if (unsent_.empty()) {
        return;
    }
    if (!history_.empty()) {
        auto& parts = history_.edit(history_.size() - 1).parts;
        for (const auto& mail : unsent_ | std::views::reverse) { // other mail may stand between
            const auto text = render_mail(mail);
            for (auto& part : parts | std::views::reverse) {
                auto* said = std::get_if<provider::Text>(&part);
                auto* result = std::get_if<provider::ToolResult>(&part);
                auto* where = said != nullptr     ? &said->text
                              : result != nullptr ? &result->content
                                                  : nullptr;
                const auto at = where != nullptr ? where->rfind(text) : std::string::npos;
                if (at != std::string::npos) { // with the line end that joined it
                    const std::size_t before = at > 0 && (*where)[at - 1] == '\n' ? 1 : 0;
                    const std::size_t after = before == 0 && where->size() > text.size() ? 1 : 0;
                    where->erase(at - before, text.size() + before + after);
                    break;
                }
            }
        }
        // An end of turn that only these lines went on from.
        const auto* only = parts.size() == 1 ? std::get_if<provider::Text>(parts.data()) : nullptr;
        if (only != nullptr && only->text.empty()) {
            history_.pop_back();
        }
    }
    const auto typed = static_cast<std::size_t>(std::ranges::count(unsent_, false, &Mail::note));
    user_lines_.resize(user_lines_.size() - std::min(user_lines_.size(), typed));
    services_.inbox->put_back(std::exchange(unsent_, {}));
}

void Agent::after_call(const provider::ToolCall& call,
                       const CallOutcome& outcome,
                       std::vector<std::string>& reminders) {
    if (spec_.instructions) {
        auto path = string_arg(call, "path");
        if (!path.empty()) {
            const auto abs = services_.tools.cwd(spec_.name, services_.cwd) / path;
            for (auto& block : spec_.instructions->on_touch(abs)) {
                reminders.push_back(
                    std::format("<lol-reminder>{}{}</lol-reminder>", kPathRules, block));
            }
        }
    }
    if (!outcome.result.is_error) {
        note_work(ran_as(call, outcome), call);
        proof_moved_ = proof_moved_ || (ran_as(call, outcome) == "bash" &&
                                        bash_exit_code(outcome.result.content) == 0);
    }
    malformed_streak_ = outcome.malformed ? malformed_streak_ + 1 : 0;
    // Latched: a valid call later in the same reply does not undo a crossing.
    switch_model_ = switch_model_ || malformed_streak_ >= kMalformedSwitch;
}

std::expected<std::filesystem::path, std::string> Agent::spill(std::string_view stem,
                                                               std::string_view text) {
    // Created exclusively, 0600, beneath the scratch dir without following symlinks: a path
    // already in history (this agent's or a restored one's) keeps pointing at its own output.
    return create_private_unique(services_.scratch_dir, "out", stem, text);
}

std::vector<bool> Agent::apply_output_budget(std::span<const provider::ToolCall> calls,
                                             std::vector<CallOutcome>& outcomes,
                                             std::size_t reserved) {
    // Everything the model sees inline counts: notices, and the `reserved` bytes of reminders
    // and mail that follow. Each result not shown whole keeps room for its notice.
    const auto budget = step_budget();
    const auto cap = budget - std::min(budget, reserved);
    // Fair between parallel calls: the smallest results are shown whole first (ties in call
    // order), so one huge result early in the step never pushes out the small ones after it.
    std::vector<std::size_t> order(outcomes.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::ranges::stable_sort(
        order, {}, [&](std::size_t i) { return outcomes[i].result.content.size(); });
    std::vector<bool> whole(outcomes.size());
    std::size_t shown = 0;
    for (std::size_t k = 0; k < order.size(); ++k) {
        const auto size = outcomes[order[k]].result.content.size();
        const auto notices = (order.size() - k - 1) * kSpillNoticeMax;
        if (shown + size + notices > cap) {
            break; // the rest are as large or larger
        }
        whole[order[k]] = true;
        shown += size;
    }
    auto spilled_left = static_cast<std::size_t>(std::ranges::count(whole, false));
    for (std::size_t i = 0; i < outcomes.size(); ++i) {
        if (whole[i]) {
            continue;
        }
        auto& r = outcomes[i].result;
        const auto later = (--spilled_left) * kSpillNoticeMax;
        // Not shown whole: what the call recorded as read was not read (an edit reads it first).
        services_.tools.forget_reads(spec_.name, outcomes[i].forget_paths);
        if (auto saved =
                spill(std::format("{}-{}", safe_name(spec_.name), safe_name(r.call_id)), r.content);
            saved) {
            // The head stays inline (bounded), so a single oversized result still says something.
            const auto room = cap - std::min(cap, shown + later);
            const auto head_len =
                std::min(kSpillPreview, room > kSpillNoticeMax ? room - kSpillNoticeMax : 0);
            // A command's verdict is in its last lines: it keeps head and tail. A read keeps its
            // head, and the next page goes on from there.
            const bool bash = ran_as(calls[i], outcomes[i]) == "bash";
            const auto* const keys = known();
            auto head = config::first_lines(r.content, bash ? head_len / 2 : head_len, keys);
            const auto head_room = head.cut;
            const auto tail =
                bash ? line_tail(r.content, head_room, head_len - head_room, keys) : std::string{};
            const auto tail_clean = config::scrubbed_lines(tail, keys);
            // A key may be shorter than the mark in its place, and the room is for what is sent: so
            // less of the text is taken, and its marks are never cut.
            auto head_shown = config::scrubbed_lines(head.text, keys);
            while (head_shown.size() > head_room) {
                const auto over = std::min(head.cut, head_shown.size() - head_room);
                head = config::first_lines(r.content, head.cut - over, keys);
                head_shown = config::scrubbed_lines(head.text, keys);
            }
            // The next page starts at the line that the head breaks off in, so nothing is skipped:
            // a line of the saved text, where a private key has more of them than its mark.
            const auto next = static_cast<std::size_t>(std::ranges::count(head.text, '\n')) + 1;
            r.content = std::format("{}{}[… output saved: {} ({} lines, {} bytes). Next: {}]{}{}",
                                    head_shown,
                                    head.text.empty() ? "" : "\n",
                                    saved->string(),
                                    line_count(r.content),
                                    r.content.size(),
                                    tools::page_call(*saved, next),
                                    tail.empty() ? "" : "\n",
                                    config::last_bytes(tail_clean, tail.size(), keys));
        } else {
            r.content = std::format(
                "output dropped: this step passed its {} KB output budget and saving it failed "
                "({}); rerun the call on its own",
                budget / 1024,
                saved.error());
            r.is_error = true;
        }
        shown += r.content.size();
    }
    return whole;
}

std::expected<void, std::string>
Agent::restore(provider::Messages history,
               std::uint64_t prefix,
               std::optional<std::chrono::system_clock::time_point> sent_at) {
    if (started_) {
        return std::unexpected(std::format(
            "agent {}: restore after the agent ran; resume seeds a fresh agent only", spec_.name));
    }
    history_ = std::move(history);
    prefix_ = prefix;
    pictures_ = true; // for all this knows
    sent_at_ = sent_at;
    sent_model_ = model();
    return {};
}

asio::awaitable<TurnEnd> Agent::run(std::string user_text) {
    // The turn runs on the strand cancel() emits on, so a cancellation check and the slot a
    // stream or tool call installs can never race the emit (from any thread).
    auto end =
        co_await asio::co_spawn(strand_, run_on_strand(std::move(user_text)), asio::use_awaitable);
    if (end.status == TurnEnd::Status::cancelled) {
        // Taken a moment before the Esc, and no request carried them: the user is owed the turn
        // they asked for.
        put_back_unsent();
    }
    co_return end;
}

asio::awaitable<bool> Agent::news(Since since, std::optional<std::chrono::milliseconds> at_most) {
    const auto until = at_most ? std::chrono::steady_clock::now() + *at_most
                               : std::chrono::steady_clock::time_point::max();
    co_return co_await asio::co_spawn(strand_, take_news(since, until), asio::use_awaitable);
}

asio::awaitable<bool> Agent::take_news(Since since, std::chrono::steady_clock::time_point until) {
    const auto news = co_await wait_for_news(Hold::all, since, until);
    if (!news.empty()) {
        add_user_text(history_, join(news, "\n"));
    }
    co_return !news.empty();
}

asio::awaitable<bool> Agent::take_landed(std::function<void()> waits) {
    std::vector<std::string> later;
    auto news = co_await news_behind_report(Hold::merged, later, std::move(waits));
    const bool came = !news.empty();
    std::ranges::move(news, std::back_inserter(later));
    if (!later.empty()) {
        tell(history_, join(later, "\n"));
    }
    co_return came;
}

asio::awaitable<std::vector<std::string>>
Agent::news_behind_report(Hold hold, std::vector<std::string>& later, std::function<void()> waits) {
    for (;;) {
        auto news = co_await wait_for_news(
            hold, Since::run, std::chrono::steady_clock::time_point::max(), waits);
        if (news.empty() || !std::ranges::all_of(news, tells_of_a_stop)) {
            co_return news;
        }
        // Nothing to add to the report, and the whole context to send for it: it can wait.
        std::ranges::move(news, std::back_inserter(later));
    }
}

asio::awaitable<std::optional<TurnEnd>> Agent::end_turn(std::string said, Report& report) {
    if (const auto rest = after_written_call(said, tools_); rest) {
        const bool reports = is_final_report(*rest);
        if (reports) {
            said = std::string(*rest); // the user reads no raw call
        }
        if (!std::exchange(asked_written_, true)) {
            if (reports) {
                report.add(said);
            }
            history_.push_back(
                user_message("That call was written as text, so it did not run. Make it as a tool "
                             "call, or finish without it. If it is the answer itself, send it "
                             "again as it is."));
            co_return std::nullopt;
        }
    }
    // The final report of a run waits for what its merges started: red there is the run's own work.
    // Here already, and not only in drive(): the judge then reads the last report, not the one that
    // came too early.
    const auto done = spec_.reported == &is_final_report ? Hold::merged : Hold::agents;
    const auto hold = spec_.reported(said)       ? done
                      : spec_.waits_for_commands ? Hold::all
                                                 : Hold::what_ends;
    std::vector<std::string> later; // goes with the next request, whichever agent makes it
    auto mail = is_final_report(said) ? co_await news_behind_report(hold, later)
                                      : co_await wait_for_news(hold, Since::run);
    if (mail.empty() && !cancelled_ && said.empty()) {
        // Nothing said is no report: once more, then the provider is to blame.
        if (!std::exchange(asked_empty_, true)) {
            history_.push_back(
                user_message("Your reply was empty. Answer the request, or say what stops you."));
            co_return std::nullopt;
        }
        asked_empty_ = false;
        co_return TurnEnd{.status = TurnEnd::Status::failed,
                          .text = "the model answered with an empty reply twice",
                          .cause = Failure::Cause::provider,
                          .stopped = true};
    }
    asked_empty_ = false;
    report.add(std::move(said));
    const bool over = mail.empty();
    std::ranges::move(mail, std::back_inserter(later));
    if (!later.empty()) {
        tell(history_, join(later, "\n"));
    }
    if (over) {
        co_return TurnEnd{cancelled_ ? TurnEnd::Status::cancelled : TurnEnd::Status::end_turn,
                          report.text()};
    }
    co_return std::nullopt;
}

struct Agent::Asked {
    std::optional<std::expected<provider::Message, provider::Error>> reply{}; // unset: it threw
    std::string model{};                                                      // who answered
    std::string threw{};
    std::string shown{}; // the text that came, whether or not the reply ever ended
};

asio::awaitable<Agent::Asked> Agent::ask_model(provider::Request& req) {
    Asked out;
    ForwardSink sink(services_, spec_.name);
    const auto sig = signal();
    unsent_.clear();
    warmed_ = 0;
    // This call tries the agent's model, then the rest of its list, in order: the next one
    // stands in for this call only (docs/idea/04 § Dynamic).
    std::vector<std::string> models;
    std::size_t offset = 0;
    if (!spec_.models.empty()) {
        offset = std::min(model_index_, spec_.models.size() - 1);
        // Asked on, it is the agent's own model that is waited for: the others had their turn.
        const auto first = spec_.models.begin() + static_cast<std::ptrdiff_t>(offset);
        models.assign(first, asks_on_ ? first + 1 : spec_.models.end());
    }
    services_.observer.on_ask(spec_.name, models.empty() ? req.model : models.front());
    const auto switched = [this, tell = failover_notice(services_.observer)](
                              std::string_view from, std::string_view to, const auto& why) {
        tell(from, to, why);
        // What it refused stays in the conversation, and it would refuse each step after this too.
        if (provider::refuses_content(why) && from == model() &&
            model_index_ + 1 < spec_.models.size()) {
            ++model_index_;
        }
    };
    const std::size_t content_failover =
        spec_.content_failover > offset ? spec_.content_failover - offset : 0;
    try {
        out.reply =
            co_await asio::co_spawn(strand_,
                                    stream_through(services_.model,
                                                   req,
                                                   sink,
                                                   std::move(models),
                                                   &out.model,
                                                   switched,
                                                   content_failover),
                                    asio::bind_cancellation_slot(sig->slot(), asio::use_awaitable));
    } catch (const std::exception& e) {
        out.threw = e.what(); // Esc aborts the stream by throwing operation_aborted
    }
    out.shown = std::move(sink.shown());
    if (out.model.empty()) {
        out.model = req.model;
    }
    // A call that nobody answered has cached nothing: what the one before it did still stands.
    if (auto began = sink.began(); began || (out.reply && *out.reply)) {
        sent_at_ = began ? *began : wall_now(services_);
        sent_model_ = out.model;
    }
    co_return out;
}

void Agent::count_usage(const provider::Message& reply, std::string_view answered) {
    usage_.in += reply.usage.in;
    usage_.out += reply.usage.out;
    usage_.cache_read += reply.usage.cache_read;
    usage_.cache_write += reply.usage.cache_write;
    services_.observer.on_usage(
        spec_.name, services_.model.acting(answered, spec_.name), reply.usage);
}

asio::awaitable<bool> Agent::go_on_after_cut(const provider::Error& error) {
    if (reply_limit_ == 0 && error.likely.out >= kLongReply) {
        // Told and bounded: a model that forgets it ends its reply itself, and nothing is lost.
        reply_limit_ = error.likely.out / 2;
        services_.observer.on_notice(
            std::format("{}: {}; asking for shorter replies", spec_.name, error.message));
        tell(history_,
             "<lol-reminder>The connection cut off your last replies before they ended, again and "
             "again: nothing of them arrived. Keep each reply short from here on: few words, one "
             "call at a time, and a long file in parts (write the first, add the rest with "
             "edits).</lol-reminder>");
        co_return true;
    }
    if (model_index_ + 1 < spec_.models.size()) {
        const std::string from(model());
        ++model_index_;
        services_.observer.on_notice(
            std::format("▶ failover: {} → {} ({})", from, model(), error.message));
        co_return true;
    }
    if (cut_waits_ == spec_.cut_waits.size()) {
        co_return false;
    }
    const auto pause = spec_.cut_waits.at(cut_waits_++);
    services_.observer.on_notice(std::format("{}: {}; asking again in {}, or once you type a line",
                                             spec_.name,
                                             error.message,
                                             std::chrono::ceil<std::chrono::minutes>(pause)));
    const auto until = std::chrono::steady_clock::now() + pause;
    while (!cancelled_ && std::chrono::steady_clock::now() < until &&
           (!services_.inbox || services_.inbox->count("user") == 0)) {
        alarm_->timer.expires_at(until);
        (void)co_await alarm_->timer.async_wait(asio::as_tuple(asio::use_awaitable));
    }
    if (const auto mail = collect_mail(); !mail.empty()) {
        tell(history_, join(mail, "\n"));
    }
    co_return true;
}

asio::awaitable<std::optional<TurnEnd>> Agent::after_error(const provider::Error& error) {
    const bool too_large = provider::over_size(error) && !names_an_image(error);
    // The pictures are not to blame.
    const bool overflow = provider::is_context_overflow(error) || too_large;
    const bool refused = provider::refuses_content(error);
    broken_since_ = error.broken_since;
    const auto was = history_;
    if (too_large) {
        // Half of it at once: what the vendor has cached is written anew from the first of them on,
        // and that should not come back with every picture.
        const auto dropped = drop_oldest_images(history_, error.request_bytes / 2, kTooManyBytes);
        if (dropped > 0) {
            forget_gone(was);
            services_.observer.on_notice(std::format(
                "{}: {} MB is more than the provider takes at once; going on without the {} "
                "oldest picture{}",
                spec_.name,
                (error.request_bytes + 999'999) / 1'000'000,
                dropped,
                dropped == 1 ? "" : "s"));
            co_return std::nullopt;
        }
    }
    if ((refused || error.only_this) && !std::exchange(content_left_out_, true) &&
        leave_out_last_output(history_, provider::describe(error))) {
        forget_gone(was);
        if (error.output_started) {
            services_.observer.on_restart(spec_.name);
        }
        services_.observer.on_notice(std::format("{}: {}; going on without the last tool output",
                                                 spec_.name,
                                                 provider::describe(error)));
        co_return std::nullopt;
    }
    // A picture the provider named is the one at fault: only its message's go. A refusal
    // that names none, from a model not known to see, is pictures as such.
    const bool again =
        !overflow && !refused &&
        ((names_an_image(error) && drop_refused_images(history_, error)) ||
         (may_refuse_images(error) && limits_.images != true && drop_images(history_, kNoImages)));
    if (overflow && spec_.compact.mode == CompactPolicy::Mode::off) {
        // The user turned compaction off: say what to do, not what the provider said.
        co_return TurnEnd{TurnEnd::Status::failed, std::string(kContextFull)};
    }
    if (overflow && ++overflows_ <= kOverflowTries && services_.compactor != nullptr) {
        co_return co_await compact_for_request(Why::overflow);
    }
    // It was not the newest output: something older, or how long it all is. A compaction changes
    // both, once; with one message there is nothing to change.
    if (error.only_this && overflows_ == 0 && history_.size() > 1 &&
        spec_.compact.mode != CompactPolicy::Mode::off && services_.compactor != nullptr) {
        ++overflows_;
        services_.observer.on_notice(std::format(
            "{}: {}; going on with a compacted history", spec_.name, provider::describe(error)));
        co_return co_await compact_for_request(Why::overflow);
    }
    // Signed thinking replayed behind bytes lol rewrote: without it the request is
    // whole, once. Nothing left to strip means the refusal was about something else.
    if (provider::refuses_thinking(error) && !std::exchange(thinking_retried_, true) &&
        strip_all_thinking(history_) > 0) {
        co_return std::nullopt;
    }
    if (again) {
        co_return std::nullopt;
    }
    const bool cut = provider::is_cut_off(error);
    if (cut && co_await go_on_after_cut(error)) {
        co_return std::nullopt;
    }
    // The run would end here, over what may be a provider that is ill for a while: main asks on.
    // Not a subagent: that would hold main up, which can give the work to another model.
    if (error.only_this && spec_.role == "main" && !std::exchange(asks_on_, true)) {
        co_return std::nullopt;
    }
    auto why = failure_of(error, "provider error: ");
    if (cut) {
        why.message += std::format(
            ". lol asked again{} for {}. What was done stands",
            reply_limit_ > 0 ? ", also for shorter replies," : "",
            std::chrono::ceil<std::chrono::minutes>(std::accumulate(
                spec_.cut_waits.begin(), spec_.cut_waits.end(), std::chrono::milliseconds{})));
        if (spec_.role == "main") {
            why.message += std::format(": {}, after `/model` with another model", spec_.go_on);
        }
    }
    if ((error.back_at || error.only_this) && spec_.role != "main") {
        why.message += ". Give its work to another model: `task {model}`, or `set_models` "
                       "for all that come";
    }
    if (error.only_this && spec_.role == "main") {
        why.message += std::format(". What was done stands: {}, after `/model` with another model",
                                   spec_.go_on);
    }
    if (refused && spec_.role == "main") {
        why.message += std::format(
            ". It is not your key or your credit: {}, after `/model` with another model",
            spec_.go_on);
    }
    co_return TurnEnd{TurnEnd::Status::failed, std::move(why.message), why.cause};
}

void Agent::keep_stopped_reply(Asked& asked) {
    if (asked.shown.find_first_not_of(" \t\r\n") == std::string::npos) {
        return;
    }
    provider::Message said;
    said.role = provider::Role::assistant;
    said.parts.emplace_back(provider::Text{std::move(asked.shown)});
    said.stop = provider::StopReason::max_tokens; // never taken for a whole answer
    said.model = asked.model;
    history_.push_back(std::move(said));
}

asio::awaitable<TurnEnd> Agent::run_on_strand(std::string user_text) {
    started_ = true;
    if (cancelled_) {
        co_return TurnEnd{TurnEnd::Status::cancelled, {}}; // the text is not kept for later
    }
    services_.tools.begin_turn(spec_.name);
    take_tools();
    truncated_streak_ = 0; // a new request gets its own retries
    overflows_ = 0;
    reply_limit_ = 0;
    cut_waits_ = 0;
    asks_on_ = false;
    broken_since_.reset();
    cut_text_.clear(); // and a report of its own
    asked_written_ = false;
    heard_ = true;
    if (!user_text.empty()) {
        add_user_text(history_, std::move(user_text));
    }
    Report report; // mail that comes after it brings a reply that must not replace it
    auto end = co_await take_turns(report);
    if (report.kept()) { // written, and then the turn did not come to its end: still delivered
        if (end.status == TurnEnd::Status::cancelled) {
            end.text = report.text();
        } else if (end.status == TurnEnd::Status::failed || end.stopped) {
            end.reported = report.text();
        }
    }
    co_return end;
}

asio::awaitable<TurnEnd> Agent::take_turns(Report& report) {
    const auto esc = [] { return TurnEnd{.status = TurnEnd::Status::cancelled, .text = {}}; };
    for (;;) {
        if (cancelled_) {
            co_return esc();
        }
        if (spec_.max_turns > 0 && ++turns_ > spec_.max_turns) {
            co_return TurnEnd{TurnEnd::Status::failed,
                              std::format("stopped: --max-turns {} reached", spec_.max_turns)};
        }
        if (services_.hand_over != nullptr) {
            co_await hand_over_bound();
            if (cancelled_) {
                co_return esc();
            }
        }
        if (auto end = co_await compact_for_request(Why::due)) {
            co_return cancelled_ ? esc() : std::move(*end);
        }
        co_await begin_step();
        if (cancelled_) {
            co_return esc();
        }
        if (limits_.images == false && std::exchange(pictures_, false)) {
            (void)drop_images(history_, kNoImages); // taken in by a model that could see them
        }

        auto req = request_shape();
        req.messages = history_;
        req.max_tokens = wanted_reply(); // of which each model of the list gets what it can give
        req.long_reply = reply_limit_ == 0;
        req.broken_since = broken_since_;
        req.ask_on = asks_on_;
        auto asked = co_await ask_model(req);
        if (cancelled_) {
            if (asked.reply && *asked.reply &&
                (*asked.reply)->stop != provider::StopReason::error) {
                count_usage(**asked.reply, asked.model); // it was whole when the Esc came: paid for
            }
            keep_stopped_reply(asked);
            co_return esc();
        }
        req.messages.clear(); // what a compaction drops during the step is freed at once
        const auto& answered = asked.model;
        if (!asked.reply) {
            co_return TurnEnd{TurnEnd::Status::failed,
                              "provider stream threw: " + asked.threw,
                              Failure::Cause::provider};
        }
        auto& reply = *asked.reply;
        if (!reply) {
            if (auto end = co_await after_error(reply.error())) {
                co_return std::move(*end);
            }
            --turns_; // asking again is not another turn
            continue;
        }
        overflows_ = 0;
        cut_waits_ = 0;
        thinking_retried_ = false;
        content_left_out_ = false;
        asks_on_ = false;
        broken_since_.reset();
        if (reply->stop == provider::StopReason::error) {
            // A failed reply is neither history nor work: its calls are never dispatched.
            auto said = provider::text_of(*reply);
            co_return TurnEnd{TurnEnd::Status::failed,
                              "the provider ended the reply with an error" +
                                  (said.empty() ? std::string{} : ": " + said),
                              cause_of(reply->stop)};
        }
        reply->role = provider::Role::assistant;
        if (reply->model.empty()) {
            reply->model = answered;
        }
        count_usage(*reply, answered);
        history_.push_back(std::move(*reply));
        if (settling_ && has_reading(history_)) {
            settled_ = estimate_tokens(history_);
            settling_ = false;
        }

        // The limit of whoever answered may be another than the one that was asked for: longer
        // where the level allows it, shorter for one that stands in.
        const auto out = history_.back().usage.out;
        const auto written = out > 0 ? out : req.max_tokens;
        cut_at_ = history_.back().stop == provider::StopReason::max_tokens ? written : 0;
        std::vector<provider::ToolCall> calls;
        for (const auto* c : tool_calls_of(history_.back())) {
            calls.push_back(*c);
        }
        if (calls.empty() && history_.back().stop == provider::StopReason::max_tokens) {
            // Cut at the output limit: never a finished turn. Ask for the rest, a few times.
            if (++truncated_streak_ > kTruncatedRetries) {
                co_return TurnEnd{.status = TurnEnd::Status::failed,
                                  .text =
                                      std::format("the model's reply was cut at max_tokens ({}) "
                                                  "{} times in a row",
                                                  cut_at_,
                                                  kTruncatedRetries + 1),
                                  .stopped = true};
            }
            cut_text_ += provider::text_of(history_.back()); // the report's first part
            history_.push_back(user_message(
                "Your reply was cut off at the output limit. Continue exactly where it stopped; "
                "if it was long, be more concise."));
            continue;
        }
        truncated_streak_ = 0;
        // The parts of a reply continued after cuts, joined: the report starts in the first.
        const auto continued = std::exchange(cut_text_, {});
        const auto said = continued + provider::text_of(history_.back());
        if (calls.empty()) {
            if (auto end = co_await end_turn(said, report)) {
                co_return std::move(*end);
            }
            continue;
        }
        if (is_final_report(said)) {
            report.add(said); // with a last push beside it: "Pushed." must not take its place
        }

        // Each batch opens into the calls it carries, which from here on are calls like any
        // other; one that cannot open stays itself, and run_one refuses it.
        auto opened = open_reply(calls, opens_batches_);
        const auto labels = label_bytes(opened);
        auto& [flat, batch_of, first_of] = opened;
        std::vector<const provider::ToolCall*> ptrs;
        for (const auto& c : flat) {
            ptrs.push_back(&c);
        }
        std::vector<Ran> ran;
        dead_in_step_ = 0;
        co_await hold_looks(flat);
        std::vector<CallOutcome> outcomes;
        if (std::ranges::contains(flat, "ask", &provider::ToolCall::name)) {
            outcomes = co_await run_calls(ptrs, batch_of, ran); // the user may be away for hours
        } else {
            auto awaited =
                co_await asio::experimental::make_parallel_group(
                    asio::co_spawn(strand_, run_calls(ptrs, batch_of, ran), asio::deferred),
                    asio::co_spawn(strand_, keep_warm(), asio::deferred))
                    .async_wait(asio::experimental::wait_for_one(), asio::use_awaitable);
            auto& [order, failed, done, stopped] = awaited;
            if (failed) {
                std::rethrow_exception(failed);
            }
            outcomes = std::move(done);
        }
        const auto tried =
            flat.size() - static_cast<std::size_t>(std::ranges::count(ran, Ran::skipped));
        dead_steps_ = dead_in_step_ < tried ? 0 : dead_steps_ + (cut_at_ > 0 ? 2 : 1);
        held_ += std::ranges::max(outcomes, {}, &CallOutcome::waited).waited; // side by side
        // Asked with nobody to answer: the step's results go into the history, then the run stops.
        const bool stops = std::ranges::any_of(outcomes, &CallOutcome::ends_run);

        ++quiet_; // an edit among the calls starts it over
        std::vector<std::string> reminders;
        std::vector<Body> bodies(flat.size());
        {
            const auto pointed = pointed_; // before this step: twice in one reply is not again
            std::pmr::monotonic_buffer_resource arena(&pool_);
            for (std::size_t i = 0; i < flat.size(); ++i) {
                if (ran[i] == Ran::skipped) {
                    continue; // it did not run
                }
                const auto fp = call_fingerprint(flat[i], arena);
                const auto count = repeats_[fp].count;
                const auto runs = repeats_[fp].runs;
                const bool nothing_new = note_seen(flat[i], outcomes[i], fp);
                bodies[i] = point_back(flat[i], outcomes[i], fp, pointed.contains(fp));
                if (count >= kLoopNote && count < kLoopRefuse) {
                    outcomes[i].result.content += std::format(
                        "\n<lol-reminder>this exact call has run {} times; if it is not getting "
                        "anywhere, change approach</lol-reminder>",
                        count);
                } else if (runs % kRunsNote == 0 && runs > 0 && runs < kRunsRefuse) {
                    outcomes[i].result.content +=
                        std::format("\n<lol-reminder>this exact call has run {} times, and no file "
                                    "changed in between. {}</lol-reminder>",
                                    runs,
                                    kHowToWait);
                }
                if (nothing_new) {
                    outcomes[i].result.content += std::format(
                        "\n<lol-reminder>the last {} calls brought nothing new: each result was "
                        "already seen since the last change. Stop polling or rereading; change "
                        "approach, or wait on what you need (`bash` with `until`).</lol-reminder>",
                        kSameResultsNote);
                }
                after_call(flat[i], outcomes[i], reminders);
            }
        }
        // At most one switch per reply: the streak belongs to the model that wrote this batch.
        if (std::exchange(switch_model_, false) && model_index_ + 1 < spec_.models.size()) {
            services_.model.give_up(model(), "malformed tool calls");
            ++model_index_;
            malformed_streak_ = 0;
            dead_steps_ = 0; // the next model has not failed yet
            reminders.push_back(std::format(
                "<lol-reminder>{} malformed tool calls in a row: switched to {}</lol-reminder>",
                kMalformedSwitch,
                model()));
        }
        const auto all = [&](auto&& holds) { // for every call of the step, none of which failed
            return std::ranges::all_of(std::views::iota(std::size_t{0}, flat.size()), [&](auto i) {
                return !outcomes[i].result.is_error && holds(ran_as(flat[i], outcomes[i]));
            });
        };
        // The whole report, with the list ticked off beside it: the run is over, and one more
        // request would only bring the report again.
        const bool closes =
            is_final_report(said) && all([](std::string_view tool) { return tool == "todo"; });
        // What the user typed goes whole, never to a file: a line the model is only pointed at is a
        // line it may never read, and the run would end with it unanswered and gone.
        std::vector<std::string> typed;
        auto mail = collect_mail(&typed);
        reminders.insert(reminders.end(), mail.begin(), mail.end());
        if (!mail.empty() || !typed.empty()) {
            looks_ = 0; // a look at what the news says is work
        }
        auto joined = join(reminders, "\n");
        if (joined.size() > kReminderReserve) {
            // Mail is never dropped: past its share of the step it is saved and pointed at.
            auto saved = spill(std::format("{}-reminders", safe_name(spec_.name)), joined);
            joined = saved ? std::format("<lol-reminder>{} bytes of reminders and mail saved: {} "
                                         "— read it</lol-reminder>",
                                         joined.size(),
                                         saved->string())
                           : std::format("<lol-reminder>{} bytes of reminders and mail could "
                                         "not be shown or saved ({})</lol-reminder>",
                                         joined.size(),
                                         saved.error());
        }
        const auto whole = apply_output_budget(flat, outcomes, joined.size() + labels);
        point_within_step(bodies, outcomes, whole);

        for (auto& o : outcomes) {
            if (o.image && limits_.images == false) {
                o.result.content += "\n";
                o.result.content += kNoImages;
                o.image.reset();
                o.more_images.clear();
            }
        }
        provider::Message results;
        results.role = provider::Role::tool;
        for (std::size_t k = 0; k < calls.size(); ++k) {
            const auto from = first_of[k];
            const auto to = first_of[k + 1];
            if (batch_of[from] == kNoBatch) {
                auto& o = outcomes[from];
                results.parts.emplace_back(std::move(o.result));
                if (o.image) {
                    pictures_ = true;
                    results.parts.emplace_back(std::move(*o.image)); // right behind its result
                }
                for (auto& more : o.more_images) {
                    results.parts.emplace_back(std::move(more));
                }
                continue;
            }
            auto closed = close_batch(calls[k],
                                      std::span(flat).subspan(from, to - from),
                                      std::span(outcomes).subspan(from, to - from),
                                      std::span(ran).subspan(from, to - from));
            results.parts.emplace_back(std::move(closed.result));
            pictures_ = pictures_ || !closed.images.empty();
            for (auto& image : closed.images) {
                results.parts.emplace_back(std::move(image));
            }
        }
        if (!joined.empty()) {
            append_to_last_result(results, joined);
        }
        if (!typed.empty()) {
            append_to_last_result(results, join(typed, "\n"));
        }
        history_.push_back(std::move(results));
        services_.observer.on_exchange(spec_.name, history_);
        if (cancelled_) {
            co_return esc();
        }
        if (stops) {
            co_return TurnEnd{TurnEnd::Status::asked, {}};
        }
        if (closes && typed.empty() && mail.empty()) {
            if (auto end = co_await end_turn(said, report)) {
                co_return std::move(*end);
            }
            continue;
        }
        if (dead_steps_ >= kDeadSteps) {
            // It sends what cannot run, again and again: the turn ends here, and the judge's
            // ladder (a new approach, then the strongest model) takes over.
            dead_steps_ = 0;
            co_return TurnEnd{.text = std::format(
                                  "stopped: no call ran for many steps in a row; the last one was "
                                  "told: {}",
                                  dead_why_),
                              .stopped = true};
        }
    }
}

} // namespace lol::agent
