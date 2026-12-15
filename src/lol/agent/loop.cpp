// GCC's -Wnull-dereference runs after inlining and, under -O2 -fsanitize=thread, flags the
// strand comparison Asio reaches through any_executor::equal_ex (a pointer Asio has already
// checked); the same false positive src/lol/net silences. Suppression covers only the headers
// first included here: this file's own code keeps the warning.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnull-dereference"
#endif
#include "lol/agent/loop.hpp"

#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/agent/ownership.hpp"
#include "lol/agent/toolset.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json.hpp>

#include <algorithm>
#include <cctype>
#include <format>
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace lol::agent {

namespace asio = boost::asio;

namespace {

// Streams text deltas to the observer as they arrive; everything else is assembled by the
// provider into the returned message.
class ForwardSink final : public provider::EventSink {
public:
    ForwardSink(Observer& observer, std::string_view agent) : observer_(observer), agent_(agent) {}

    void on_event(const provider::StreamEvent& event) override {
        if (const auto* t = std::get_if<provider::TextDelta>(&event)) {
            observer_.on_text(agent_, t->text);
        }
    }

private:
    Observer& observer_;
    std::string_view agent_;
};

void canonical(const boost::json::value& v,
               std::pmr::string& out,
               std::pmr::memory_resource& arena) {
    switch (v.kind()) {
    case boost::json::kind::object: {
        std::pmr::vector<const boost::json::key_value_pair*> items(&arena);
        for (const auto& kv : v.get_object()) {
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
        break;
    }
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

std::string string_arg(const provider::ToolCall& call, std::string_view key) {
    if (const auto* v = call.args.if_contains(key); v != nullptr && v->is_string()) {
        return std::string(v->get_string());
    }
    return {};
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

std::size_t line_count(std::string_view text) {
    return static_cast<std::size_t>(std::ranges::count(text, '\n')) + (text.empty() ? 0 : 1);
}

provider::ToolResult error_result(const std::string& call_id, std::string text) {
    return provider::ToolResult{call_id, std::move(text), true};
}

} // namespace

std::uint64_t call_fingerprint(const provider::ToolCall& call, std::pmr::memory_resource& arena) {
    std::pmr::string text(&arena);
    text += call.name;
    text += '\x1f';
    canonical(boost::json::value(call.args), text, arena);
    return fnv1a(text);
}

Agent::Agent(asio::any_io_executor executor, AgentSpec spec, Services services)
    : strand_(asio::make_strand(executor)), spec_(std::move(spec)), services_(std::move(services)) {
}

std::string_view Agent::model() const {
    if (spec_.models.empty()) {
        return {};
    }
    return spec_.models[std::min(model_index_, spec_.models.size() - 1)];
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
    asio::post(strand_, [sig] { sig->emit(asio::cancellation_type::terminal); });
    for (const auto& listener : cancel_listeners_) {
        listener();
    }
}

std::vector<std::string> Agent::collect_mail() {
    std::vector<std::string> out;
    if (services_.inbox) {
        for (const auto& mail : services_.inbox->drain()) {
            out.push_back(render_mail(mail));
        }
    }
    return out;
}

asio::awaitable<std::expected<void, std::string>> Agent::compact_now() {
    co_return co_await maybe_compact(true);
}

asio::awaitable<std::expected<void, std::string>> Agent::maybe_compact(bool force) {
    const auto before = estimate_tokens(history_);
    const auto threshold = compact_threshold(spec_.compact, spec_.window, spec_.max_tokens);
    if (!force && (!threshold || before < *threshold)) {
        co_return std::expected<void, std::string>{};
    }
    if (force && services_.compactor == nullptr) {
        // Refused before anything changes: a failed /compact leaves the transcript as it was.
        co_return std::unexpected("no compact model configured: cannot summarise");
    }
    elide_old_tool_output(history_);
    auto after = estimate_tokens(history_);
    if (force || (threshold && after >= *threshold)) {
        if (services_.compactor != nullptr) {
            static const Pins no_pins;
            auto done = co_await services_.compactor->summarise(
                history_, spec_.system, services_.pins != nullptr ? *services_.pins : no_pins);
            if (!done) {
                co_return std::unexpected(done.error());
            }
            after = estimate_tokens(history_);
        }
    }
    services_.observer.on_compact(spec_.name, before, after);
    co_return std::expected<void, std::string>{};
}

std::optional<provider::ToolResult> Agent::guard(const provider::ToolCall& call) {
    std::pmr::monotonic_buffer_resource arena(&pool_);
    const auto count = ++repeats_[call_fingerprint(call, arena)];
    if (count >= kLoopRefuse) {
        return error_result(
            call.id,
            std::format("refused: this exact {} call has run {} times with nothing changed in "
                        "between. Change approach: restate the problem, list your assumptions, "
                        "test the weakest one, take a new route.",
                        call.name,
                        count));
    }
    if (services_.ownership != nullptr && (call.name == "edit" || call.name == "write")) {
        auto path = string_arg(call, "path");
        if (!path.empty()) {
            auto abs = std::filesystem::path(path).is_absolute() ? std::filesystem::path(path)
                                                                 : services_.cwd / path;
            if (auto ok = services_.ownership->check_write(spec_.name, abs); !ok) {
                return error_result(call.id, ok.error());
            }
        }
    }
    return std::nullopt;
}

asio::awaitable<CallOutcome> Agent::run_one(const provider::ToolCall& call) {
    services_.observer.on_tool(spec_.name, call);
    CallOutcome outcome;
    if (auto refused = guard(call)) {
        outcome.result = std::move(*refused);
    } else {
        // The tree a command checks is the one it started on: an edit landing while it runs
        // (another agent's) makes its result stale, not current.
        const auto started_epoch = services_.commands != nullptr ? services_.commands->epoch() : 0;
        outcome = co_await services_.tools.call(call, CallContext{spec_.name, services_.cwd});
        outcome.result.call_id = call.id;
        if (call.name == "bash" && services_.commands != nullptr) {
            if (auto code = bash_exit_code(outcome.result.content)) {
                services_.commands->record(
                    CommandRecord{spec_.name, string_arg(call, "command"), *code, started_epoch});
            }
        }
        // A successful state-changing call starts a new situation at once: identical reads or
        // test runs after it, even later in the same reply, are not a loop.
        // Only a file change counts as one: a serial `bash true` changes nothing it can prove.
        if (!outcome.result.is_error && is_edit_tool(call.name)) {
            std::pmr::monotonic_buffer_resource arena(&pool_);
            const auto fp = call_fingerprint(call, arena);
            std::erase_if(repeats_, [fp](const auto& kv) { return kv.first != fp; });
        }
    }
    services_.observer.on_tool_result(spec_.name, outcome.result);
    co_return outcome;
}

asio::awaitable<std::vector<CallOutcome>>
Agent::run_calls(const std::vector<const provider::ToolCall*>& calls) {
    std::vector<CallOutcome> outcomes(calls.size());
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
    const auto sig = signal();
    std::size_t i = 0;
    while (i < calls.size()) {
        if (cancelled_) {
            outcomes[i] = cancelled_result(*calls[i]);
            ++i;
            continue;
        }
        // A run of read-only calls goes out together; anything that writes runs alone, in order.
        auto j = i + 1;
        if (services_.tools.parallel_safe(calls[i]->name)) {
            while (j < calls.size() && services_.tools.parallel_safe(calls[j]->name)) {
                ++j;
            }
        }
        if (j - i == 1) {
            try {
                outcomes[i] = co_await asio::co_spawn(
                    strand_,
                    run_one(*calls[i]),
                    asio::bind_cancellation_slot(sig->slot(), asio::use_awaitable));
            } catch (const std::exception& e) {
                outcomes[i] = aborted_result(*calls[i], e);
            }
        } else {
            using Op = decltype(asio::co_spawn(strand_, run_one(*calls[i]), asio::deferred));
            std::vector<Op> ops;
            ops.reserve(j - i);
            for (auto k = i; k < j; ++k) {
                ops.push_back(asio::co_spawn(strand_, run_one(*calls[k]), asio::deferred));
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
        i = j;
    }
    co_return outcomes;
}

void Agent::after_call(const provider::ToolCall& call,
                       const CallOutcome& outcome,
                       std::vector<std::string>& reminders) {
    if (is_edit_tool(call.name) && !outcome.result.is_error && services_.commands != nullptr) {
        services_.commands->note_change(); // earlier test runs checked an older tree
    }
    if (spec_.instructions) {
        auto path = string_arg(call, "path");
        if (!path.empty()) {
            for (auto& block : spec_.instructions->on_touch(path)) {
                reminders.push_back(std::format(
                    "<lol-reminder>Instructions for this path:\n{}</lol-reminder>", block));
            }
        }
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

void Agent::apply_output_budget(std::vector<CallOutcome>& outcomes, std::size_t reserved) {
    // Everything the model sees inline counts: notices, and the `reserved` bytes of reminders
    // and mail that follow. Each result still to come keeps room for its notice.
    const auto cap = kStepOutputBudget - std::min(kStepOutputBudget, reserved);
    std::size_t shown = 0;
    for (std::size_t i = 0; i < outcomes.size(); ++i) {
        auto& r = outcomes[i].result;
        const auto later = (outcomes.size() - i - 1) * kSpillNoticeMax;
        if (shown + r.content.size() + later <= cap) {
            shown += r.content.size();
            continue;
        }
        if (auto saved =
                spill(std::format("{}-{}", safe_name(spec_.name), safe_name(r.call_id)), r.content);
            saved) {
            // The head stays inline (bounded), so a single oversized result still says something.
            const auto room = cap - std::min(cap, shown + later);
            const auto head_len =
                std::min(kSpillPreview, room > kSpillNoticeMax ? room - kSpillNoticeMax : 0);
            const auto head = utf8_prefix(r.content, head_len);
            r.content = std::format("{}{}[… output saved: {} ({} lines, {} bytes) — page it with "
                                    "read/grep]",
                                    head,
                                    head.empty() ? "" : "\n",
                                    saved->string(),
                                    line_count(r.content),
                                    r.content.size());
            shown += r.content.size();
        } else {
            r.content = std::format(
                "output dropped: this step passed the 60 KB output budget and saving it failed "
                "({}); rerun the call on its own",
                saved.error());
            r.is_error = true;
            shown += r.content.size();
        }
    }
}

std::expected<void, std::string> Agent::restore(std::vector<provider::Message> history) {
    if (started_) {
        return std::unexpected(std::format(
            "agent {}: restore after the agent ran; resume seeds a fresh agent only", spec_.name));
    }
    history_ = std::move(history);
    return {};
}

// GCC 14 (PR 109224) inlines Asio's awaitable frame operator new down to aligned_alloc in this
// coroutine's ramp under -O2 and then reports the frame's own operator delete as a mismatch. It
// is the pair Asio declares; the false positive is scoped to this one function, as in
// src/lol/provider/fuel.cpp.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
asio::awaitable<TurnEnd> Agent::run(std::string user_text) {
    // The turn runs on the strand cancel() emits on, so a cancellation check and the slot a
    // stream or tool call installs can never race the emit (from any thread).
    co_return co_await asio::co_spawn(
        strand_, run_on_strand(std::move(user_text)), asio::use_awaitable);
}

asio::awaitable<TurnEnd> Agent::run_on_strand(std::string user_text) {
    started_ = true;
    if (cancelled_) {
        co_return TurnEnd{TurnEnd::Status::cancelled, {}}; // the text is not kept for later
    }
    if (!user_text.empty()) {
        services_.tools.begin_turn(spec_.name);
        truncated_streak_ = 0; // a new request gets its own retries
        // After an Esc mid-stream the last message is the unanswered user turn: extend it.
        if (!history_.empty() && history_.back().role == provider::Role::user) {
            history_.back().parts.emplace_back(provider::Text{"\n\n" + user_text});
        } else {
            history_.push_back(user_message(std::move(user_text)));
        }
    }
    for (;;) {
        if (cancelled_) {
            co_return TurnEnd{TurnEnd::Status::cancelled, {}};
        }
        if (spec_.max_turns > 0 && ++turns_ > spec_.max_turns) {
            co_return TurnEnd{TurnEnd::Status::failed,
                              std::format("stopped: --max-turns {} reached", spec_.max_turns)};
        }
        {
            // Bound to Esc like the stream, and checked again: compaction may be what Esc hit.
            const auto sig = signal();
            std::optional<std::expected<void, std::string>> compacted;
            std::string internal_error;
            try {
                compacted = co_await asio::co_spawn(
                    strand_,
                    maybe_compact(false),
                    asio::bind_cancellation_slot(sig->slot(), asio::use_awaitable));
            } catch (const std::exception& e) {
                internal_error = e.what();
            }
            if (cancelled_) {
                co_return TurnEnd{TurnEnd::Status::cancelled, {}};
            }
            if (!compacted) {
                co_return TurnEnd{TurnEnd::Status::failed, "compaction threw: " + internal_error};
            }
            if (!*compacted) {
                co_return TurnEnd{TurnEnd::Status::failed, compacted->error()};
            }
        }

        const auto defs = services_.tools.defs();
        provider::Request req;
        req.model = std::string(model());
        req.system = spec_.system;
        req.messages = history_;
        req.tools = defs;
        req.max_tokens = spec_.max_tokens;
        req.cache_key = spec_.name;
        ForwardSink sink(services_.observer, spec_.name);
        std::optional<std::expected<provider::Message, provider::Error>> streamed;
        std::string internal_error;
        const auto sig = signal();
        try {
            streamed = co_await asio::co_spawn(
                strand_,
                services_.model.stream(req, sink),
                asio::bind_cancellation_slot(sig->slot(), asio::use_awaitable));
        } catch (const std::exception& e) {
            internal_error = e.what(); // Esc aborts the stream by throwing operation_aborted
        }
        if (cancelled_) {
            co_return TurnEnd{TurnEnd::Status::cancelled, {}};
        }
        if (!streamed) {
            co_return TurnEnd{TurnEnd::Status::failed, "provider stream threw: " + internal_error};
        }
        auto& reply = *streamed;
        if (!reply) {
            co_return TurnEnd{TurnEnd::Status::failed,
                              "provider error: " + provider::describe(reply.error())};
        }
        if (reply->stop == provider::StopReason::error) {
            // A failed reply is neither history nor work: its calls are never dispatched.
            auto said = provider::text_of(*reply);
            co_return TurnEnd{TurnEnd::Status::failed,
                              "the provider ended the reply with an error" +
                                  (said.empty() ? std::string{} : ": " + said)};
        }
        reply->role = provider::Role::assistant;
        if (reply->model.empty()) {
            reply->model = std::string(model());
        }
        usage_.in += reply->usage.in;
        usage_.out += reply->usage.out;
        usage_.cache_read += reply->usage.cache_read;
        usage_.cache_write += reply->usage.cache_write;
        services_.observer.on_usage(spec_.name, reply->model, reply->usage);
        history_.push_back(std::move(*reply));

        std::vector<provider::ToolCall> calls;
        for (const auto* c : tool_calls_of(history_.back())) {
            calls.push_back(*c);
        }
        if (calls.empty() && history_.back().stop == provider::StopReason::max_tokens) {
            // Cut at the output limit: never a finished turn. Ask for the rest, a few times.
            if (++truncated_streak_ > kTruncatedRetries) {
                co_return TurnEnd{TurnEnd::Status::failed,
                                  std::format("the model's reply was cut at max_tokens ({}) {} "
                                              "times in a row",
                                              spec_.max_tokens,
                                              kTruncatedRetries + 1)};
            }
            history_.push_back(user_message(
                "Your reply was cut off at the output limit. Continue exactly where it stopped; "
                "if it was long, be more concise."));
            continue;
        }
        truncated_streak_ = 0;
        if (calls.empty()) {
            auto mail = collect_mail();
            if (mail.empty()) {
                co_return TurnEnd{TurnEnd::Status::end_turn, provider::text_of(history_.back())};
            }
            std::string text;
            for (const auto& m : mail) {
                text += text.empty() ? m : "\n" + m;
            }
            history_.push_back(user_message(std::move(text)));
            continue;
        }

        std::vector<const provider::ToolCall*> ptrs;
        for (const auto& c : calls) {
            ptrs.push_back(&c);
        }
        auto outcomes = co_await run_calls(ptrs);

        std::vector<std::string> reminders;
        {
            std::pmr::monotonic_buffer_resource arena(&pool_);
            for (std::size_t i = 0; i < calls.size(); ++i) {
                const auto fp = call_fingerprint(calls[i], arena);
                const auto count = repeats_[fp];
                if (count >= kLoopNote && count < kLoopRefuse) {
                    outcomes[i].result.content += std::format(
                        "\n<lol-reminder>this exact call has run {} times; if it is not getting "
                        "anywhere, change approach</lol-reminder>",
                        count);
                }
                after_call(calls[i], outcomes[i], reminders);
            }
        }
        // At most one switch per reply: the streak belongs to the model that wrote this batch.
        if (std::exchange(switch_model_, false) && model_index_ + 1 < spec_.models.size()) {
            ++model_index_;
            malformed_streak_ = 0;
            reminders.push_back(std::format(
                "<lol-reminder>{} malformed tool calls in a row: switched to {}</lol-reminder>",
                kMalformedSwitch,
                model()));
        }
        auto mail = collect_mail();
        reminders.insert(reminders.end(), mail.begin(), mail.end());
        std::string joined;
        for (const auto& r : reminders) {
            joined += joined.empty() ? r : "\n" + r;
        }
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
        apply_output_budget(outcomes, joined.size());

        provider::Message results;
        results.role = provider::Role::tool;
        for (auto& o : outcomes) {
            results.parts.emplace_back(std::move(o.result));
        }
        if (!joined.empty()) {
            append_to_last_result(results, joined);
        }
        history_.push_back(std::move(results));
        services_.observer.on_exchange(spec_.name, history_);
        if (cancelled_) {
            co_return TurnEnd{TurnEnd::Status::cancelled, {}};
        }
    }
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

} // namespace lol::agent
