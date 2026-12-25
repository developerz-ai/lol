// Seeded walks through the states of one run: a model that answers anything (calls, batches, cut
// and empty replies, refusals, errors), tools and a judge that answer anything, and lines, mail,
// background work and an Esc that arrive at every point where the loop waits. After each step the
// walk checks what holds whatever happened: nothing said is lost or told twice, no call runs twice,
// a request is one a strict vendor takes and starts as the one before it did, which the vendor has
// cached, a line that points at a result points at it, and every run ends.
//
// One thread and no clock, so a seed is one walk: `LOL_WALK_SEED=<n>` runs just that one, and a
// failure prints its seed and what happened up to there.

#include "lol/agent/batch.hpp"
#include "lol/agent/compact.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/agent/run.hpp"
#include "lol/tools/state.hpp"

#include "support/agent_fakes.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;
using lol::provider::StopReason;
using lol::provider::ToolCall;
using lol::provider::ToolDef;
using lol::provider::ToolResult;

constexpr std::string_view kSummaryPrompt = "SUMMARISE THE SESSION";

std::size_t times_in(std::string_view text, std::string_view what) {
    std::size_t n = 0;
    for (auto at = text.find(what); at != text.npos; at = text.find(what, at + what.size())) {
        ++n;
    }
    return n;
}

asio::awaitable<void> give_way() {
    co_await asio::post(co_await asio::this_coro::executor, asio::use_awaitable);
}

class CountingObserver final : public Observer {
public:
    void on_compact(std::string_view /*agent*/,
                    std::int64_t /*before*/,
                    std::int64_t /*after*/) override {
        ++compactions_;
    }

    [[nodiscard]] int compactions() const { return compactions_; }

private:
    int compactions_ = 0;
};

class Walk {
public:
    Walk(asio::io_context& io, std::uint64_t seed)
        : io_(io)
        , dice_(seed)
        , inbox_(std::make_shared<Mailbox>())
        , reminders_(std::make_shared<lol::tools::Reminders>())
        , model_(*this)
        , tools_(*this)
        , hand_over_(*this)
        , judge_model_(*this) {}

    asio::awaitable<void> go();

    [[nodiscard]] bool over() const { return over_; }

    [[nodiscard]] const std::vector<std::string>& wrong() const { return wrong_; }

    [[nodiscard]] std::string trail() const {
        std::string out;
        for (const auto& step : trail_) {
            out += step + "\n";
        }
        return out;
    }

private:
    // ---- what may happen -----------------------------------------------------------------------

    std::size_t pick(std::size_t n) { return dice_() % n; }

    bool one_in(std::size_t n) { return pick(n) == 0; }

    void note(std::string step) { trail_.push_back(std::move(step)); }

    void must(bool holds, std::string_view what) {
        if (!holds && wrong_.size() < 8) {
            wrong_.push_back(std::format("{} (after step {})", what, trail_.size()));
            note(std::format("WRONG: {}", what));
        }
    }

    // Something from outside, at a point where the loop waits or calls out.
    void outside(std::string_view where) {
        clock_ += one_in(40) ? std::chrono::minutes{10} : std::chrono::seconds{1};
        if (quiet_ || !one_in(6)) {
            return;
        }
        const auto what = pick(12);
        if (what < 4 && lines_.size() < 24) { // fewer than an agent keeps
            auto line = std::format("line-{}.", lines_.size());
            note(std::format("{}: the user types {}", where, line));
            lines_.push_back(line);
            inbox_->post({.from = "user", .text = std::move(line)});
        } else if (what < 6) {
            say_as_agent(where);
        } else if (what < 7) {
            auto text = std::format("news-{}.", news_.size());
            note(std::format("{}: reminder {}", where, text));
            news_.push_back(text);
            reminders_->push(std::move(text));
        } else if (what < 9) {
            work_beside(where, one_in(2));
        } else if (what < 10 && one_in(3)) {
            esc(where);
        }
    }

    void say_as_agent(std::string_view where) {
        auto text = std::format("mail-{}.", mails_.size());
        note(std::format("{}: worker writes {}", where, text));
        mails_.push_back(text);
        inbox_->post({.from = "worker", .text = std::move(text)});
    }

    void esc(std::string_view where) {
        note(std::format("{}: Esc", where));
        stopped_ = true;
        agent_->cancel();
    }

    // A background agent, or a command: it reports in a while, and holds the run until then.
    void work_beside(std::string_view where, bool agent) {
        note(std::format("{}: {} starts beside it", where, agent ? "an agent" : "a command"));
        ++beside_;
        auto hold =
            agent ? Mailbox::expect(inbox_) : lol::tools::Reminders::expect(reminders_, one_in(2));
        asio::co_spawn(io_, report_later(std::move(hold), agent, pick(12)), asio::detached);
    }

    asio::awaitable<void> report_later(std::shared_ptr<void> hold, bool agent, std::size_t turns) {
        for (std::size_t i = 0; i < turns; ++i) {
            co_await give_way();
            outside("beside"); // between any two steps of the loop, not only where it calls out
        }
        if (agent) {
            say_as_agent("beside");
        } else {
            auto text = std::format("news-{}.", news_.size());
            note("beside: reminder " + text);
            news_.push_back(text);
            reminders_->push(std::move(text));
        }
        hold.reset();
        --beside_;
    }

    // ---- the model -----------------------------------------------------------------------------

    struct WalkModel final : Model {
        explicit WalkModel(Walk& w) : walk(w) {}

        asio::awaitable<std::expected<Message, lol::provider::Error>>
        stream(const lol::provider::Request& req, lol::provider::EventSink& sink) override {
            const bool summary = last_text(req).contains(kSummaryPrompt);
            walk.asked(req, summary);
            co_await give_way();
            walk.outside(summary ? "summary" : "asked");
            co_await give_way();
            auto reply = summary ? walk.summary() : walk.answer();
            if (!reply) {
                co_return reply;
            }
            for (const auto& part : reply->parts) {
                if (const auto* text = std::get_if<lol::provider::Text>(&part)) {
                    sink.on_event(lol::provider::TextDelta{.text = text->text, .phase = {}});
                    walk.outside(summary ? "summary" : "reply");
                    co_await give_way();
                }
            }
            reply->usage.in =
                static_cast<std::int64_t>(all_text(req.messages).size() / 4 + 50) * walk.density_;
            reply->usage.out = 10;
            if (!summary && reply->stop != StopReason::error) {
                ++walk.paid_;
                if (const auto text = lol::provider::text_of(*reply);
                    !walk.stopped_ && reply->stop != StopReason::max_tokens &&
                    is_final_report(text)) {
                    walk.reported_.push_back(text.substr(9, text.find('\n') - 9)); // its file
                }
            }
            co_return reply;
        }

        asio::awaitable<ModelLimits> limits(std::string /*model*/) override {
            co_await give_way();
            walk.outside("limits");
            co_return ModelLimits{.window = walk.window_, .max_output = 400, .images = {}};
        }

        Walk& walk;
    };

    // The judge: any verdict, a cut one, none.
    struct WalkJudge final : Model {
        explicit WalkJudge(Walk& w) : walk(w) {}

        asio::awaitable<std::expected<Message, lol::provider::Error>>
        stream(const lol::provider::Request& /*req*/, lol::provider::EventSink& /*sink*/) override {
            if (++walk.judged_ > 1'000) {
                throw std::runtime_error("a run that is judged without end");
            }
            co_await give_way();
            walk.outside("judge");
            co_await give_way();
            co_return walk.verdict();
        }

        Walk& walk;
    };

    std::expected<Message, lol::provider::Error> verdict() {
        if (quiet_) {
            note("judge: met");
            return say(R"({"verdict": "met", "gaps": []})");
        }
        if (one_in(12)) {
            note("judge: 503");
            return std::unexpected(fake_error(503, "overloaded"));
        }
        const bool met = one_in(5);
        boost::json::object v{{"verdict", met ? "met" : "not_met"}};
        boost::json::array gaps;
        for (auto n = met ? 0 : pick(3); n > 0; --n) {
            gaps.emplace_back(std::array{
                "item 1: no test covers it", "the docs are missing", "make lint was never run"}
                                  .at(pick(3)));
        }
        v["gaps"] = std::move(gaps);
        for (const auto* field : {"progress", "wait"}) {
            if (one_in(2)) {
                v[field] = one_in(2);
            }
        }
        v["answer"] = one_in(8);
        auto text = boost::json::serialize(v);
        auto reply = say(text);
        if (one_in(12)) {
            reply = say(text.substr(0, 9));
            reply.stop = StopReason::max_tokens;
        }
        note("judge: " + lol::provider::text_of(reply));
        return reply;
    }

    // Each one names a file of its own, so one that is left out shows.
    std::string report() {
        return std::format("Changed: r{}.cpp\nVerified: make test → 0\nDeferred: none", ++reports_);
    }

    std::expected<Message, lol::provider::Error> summary() {
        switch (pick(8)) {
        case 0:
            note("summary: refused");
            return std::unexpected(fake_error(500, "no summary today"));
        case 1: {
            note("summary: cut");
            auto cut = say("half a summ");
            cut.stop = StopReason::max_tokens;
            return cut;
        }
        default:
            note("summary: written");
            return say("What happened so far.");
        }
    }

    ToolCall any_call(std::string id) {
        switch (pick(12)) {
        case 0:
        case 1:
        case 2:
        case 3:
            return call(std::move(id), "read", {{"path", std::format("d{}/f.cpp", pick(4))}});
        case 4:
        case 5:
            return call(std::move(id), "bash", {{"command", std::format("make t{}", pick(3))}});
        case 6:
            return call(std::move(id), "bash", {{"command", "git status"}});
        case 7:
        case 8:
            return call(std::move(id),
                        "edit",
                        {{"path", std::format("d{}/f.cpp", pick(4))}, {"n", std::int64_t(edits_)}});
        case 9:
            return call(std::move(id), "todo", {{"items", std::int64_t(pick(3))}});
        case 10:
            return ToolCall{
                .id = std::move(id), .name = "read", .args = {}, .raw_args = R"({"path": "f)"};
        default:
            return call(std::move(id), "nonesuch", {{"x", 1}});
        }
    }

    ToolCall any_batch(std::string id) {
        boost::json::array inner;
        for (auto n = 1 + pick(3); n > 0; --n) {
            auto one = any_call({}); // a call that does not parse goes in with no arguments
            inner.push_back(boost::json::object{{"tool", one.name}, {"args", one.args}});
        }
        return call(std::move(id), "batch", {{"calls", std::move(inner)}});
    }

    std::expected<Message, lol::provider::Error> answer() {
        if (quiet_ || replies_ == 0) {
            note("reply: the report");
            return say(report());
        }
        --replies_;
        const auto what = pick(32);
        if (what < 18) {
            std::vector<ToolCall> cs;
            std::string names;
            for (auto n = 1 + pick(3); n > 0; --n) {
                auto id = std::format("c{}", ++ids_);
                cs.push_back(one_in(5) ? any_batch(std::move(id)) : any_call(std::move(id)));
                names += std::format(" {}:{} {}{}",
                                     cs.back().id,
                                     cs.back().name,
                                     boost::json::serialize(cs.back().args),
                                     cs.back().raw_args);
            }
            auto m = calls(std::move(cs),
                           one_in(8)   ? report()
                           : one_in(3) ? std::string("Looking.")
                                       : std::string{});
            if (one_in(12)) {
                m.stop = StopReason::max_tokens;
            }
            note(std::format(
                "reply: calls{}{}", names, m.stop == StopReason::max_tokens ? " (cut)" : ""));
            return m;
        }
        if (what < 21) {
            note("reply: a word");
            return say(std::format("word-{}.", replies_));
        }
        if (what < 23) {
            note("reply: the report, early");
            return say(report());
        }
        if (what < 25) {
            note("reply: empty");
            return say("");
        }
        if (what < 27) {
            note("reply: text, cut");
            auto cut = say("Changed: a.c");
            cut.stop = StopReason::max_tokens;
            return cut;
        }
        if (what < 28) {
            note("reply: ends with an error");
            auto broken = say("oh");
            broken.stop = StopReason::error;
            return broken;
        }
        if (what < 30) {
            note("reply: cut off on the way");
            auto error = fake_error(0, "");
            error.message = "connection reset";
            error.output_started = true;
            error.likely.out = one_in(2) ? 9000 : 10;
            return std::unexpected(std::move(error));
        }
        if (what < 31) {
            note("reply: does not fit");
            return std::unexpected(fake_error(
                400, R"({"error": {"message": "prompt is too long: 9 tokens > 8 maximum"}})"));
        }
        if (one_in(2)) {
            note("reply: the content is refused");
            refused_ = true;
            return std::unexpected(
                fake_error(403, R"({"error": {"type": "refusal", "message": "declined"}})"));
        }
        note("reply: 503");
        return std::unexpected(fake_error(503, "overloaded"));
    }

    // ---- the tools -----------------------------------------------------------------------------

    struct WalkTools final : Toolbox {
        explicit WalkTools(Walk& w) : walk(w) {}

        [[nodiscard]] std::vector<lol::provider::ToolDef> defs() const override {
            std::vector<lol::provider::ToolDef> out;
            for (const auto* name : {"bash", "batch", "edit", "read", "todo"}) {
                out.push_back({name, "", boost::json::object{{"type", "object"}}});
            }
            return out;
        }

        [[nodiscard]] bool parallel_safe(const ToolCall& c) const override {
            return c.name == "read";
        }

        asio::awaitable<CallOutcome> call(const ToolCall& c, const CallContext& /*ctx*/) override {
            walk.must(walk.ran_.insert(c.id).second, "call " + c.id + " ran twice");
            co_await give_way();
            walk.outside("tool " + c.id);
            co_await give_way();
            auto outcome = walk.run_tool(c);
            walk.brought_[c.id] = outcome.result.content;
            co_return outcome;
        }

        asio::awaitable<void> begin_step(std::string_view /*agent*/) override {
            co_await give_way();
            walk.outside("step");
        }

        std::shared_ptr<lol::tools::Reminders> reminders(std::string_view /*agent*/) override {
            return walk.reminders_;
        }

        Walk& walk;
    };

    CallOutcome run_tool(const ToolCall& c) {
        if (c.name == "nonesuch" || !c.raw_args.empty()) {
            return {.result = {c.id, "no such call", true}, .malformed = true};
        }
        if (c.name == "read") {
            const std::string path(c.args.at("path").as_string());
            touched_.insert(path.substr(0, 2));
            const auto version = files_[path];
            // Some short, some long enough for a line to stand in for them.
            std::string text;
            const auto lines = path == "d0/f.cpp" ? 3 : 40 * (path.at(1) - '0');
            for (auto i = 0; i < lines; ++i) {
                text += std::format("{}: {} v{} line\n", i + 1, path, version);
            }
            return {.result = ok(c, std::move(text))};
        }
        if (c.name == "edit") {
            if (one_in(6)) {
                return {.result = {c.id, "no match", true}};
            }
            const std::string path(c.args.at("path").as_string());
            touched_.insert(path.substr(0, 2));
            ++edits_;
            ++files_[path];
            return {.result = ok(c, "ok: 1 edits")};
        }
        if (c.name == "bash") {
            const std::string command(c.args.at("command").as_string());
            const auto exit =
                pick(2); // one roll a statement: compilers order arguments differently
            std::string text = std::format("exit={} ({} ms)\n", exit, pick(50));
            for (int i = 0; i < 30; ++i) {
                text += std::format("{} ran on tree {}\n", command, edits_);
            }
            return {.result = ok(c, std::move(text))};
        }
        return {.result = ok(c, "ok")};
    }

    struct WalkHandOver final : HandOver {
        explicit WalkHandOver(Walk& w) : walk(w) {}

        asio::awaitable<std::optional<std::string>> due() override {
            co_await give_way();
            walk.outside("hand-over");
            if (walk.quiet_ || !walk.one_in(8)) {
                co_return std::nullopt;
            }
            walk.note("a hand-over is due");
            co_return "The plan has landed.\n";
        }

        void done(std::int64_t /*before*/, std::expected<std::int64_t, Failure> after) override {
            walk.note(after ? "handed over" : "hand-over failed: " + after.error().message);
        }

        Walk& walk;
    };

    // ---- what has to hold ----------------------------------------------------------------------

    void asked(const lol::provider::Request& req, bool summary) {
        note(std::format(
            "{} request, {} messages", summary ? "summary" : "model", req.messages.size()));
        if (const auto refusal = strict_refusal(req)) {
            must(false, "a vendor refuses the request: " + refusal->body);
        }
        if (!summary) {
            check_start(req);
        }
        const auto text = all_text(req.messages);
        if (summary) {
            // What it reads the summary stands for, and where it writes none, lol says that the
            // messages are gone. A directory's rules come with its next touch.
            for (const auto* told : {&mails_, &news_}) {
                for (const auto& one : *told) {
                    if (text.contains(one)) {
                        sent_.insert(one);
                    }
                }
            }
            touched_.clear();
            return;
        }
        for (const auto& line : lines_) {
            must(times_in(text, "from user: " + line) <= 1, line + " is in the request twice");
        }
        for (const auto* told : {&lines_, &mails_, &news_}) {
            for (const auto& one : *told) {
                if (text.contains(one)) {
                    sent_.insert(one);
                }
            }
        }
        check_lines(req.messages);
        for (const auto& dir : std::exchange(touched_, {})) {
            must(text.contains("rule-" + dir),
                 "it works in " + dir + " and does not know the rules there");
        }
    }

    // It starts with all of the request before it, or the vendor reads what it has cached as new. A
    // request that was never answered may be sent again with more on its last message; one whose
    // content was refused, without that message's output. Only a compaction, or a cache that is
    // gone by now, lets lol write the rest anew.
    void check_start(const lol::provider::Request& req) {
        const auto compactions = observer_.compactions();
        const bool cached = compactions == compactions_ && req.model == last_.model &&
                            clock_ - last_at_ <= cache_life(last_.messages);
        compactions_ = compactions;
        last_at_ = clock_;
        const auto last = std::exchange(last_, req);
        const bool refused = std::exchange(refused_, false);
        if (!cached || last.messages.empty()) {
            return;
        }
        must(req.system == last.system && req.system_tail == last.system_tail &&
                 std::ranges::equal(req.tools, last.tools, {}, &ToolDef::name, &ToolDef::name),
             "another prompt or other tools stand before the same conversation");
        const auto end = last.messages.size() - 1;
        if (req.messages.size() <= end) {
            must(false, "messages of the last request are gone");
            return;
        }
        for (std::size_t i = 0; i < end; ++i) {
            must(req.messages[i] == last.messages[i],
                 std::format("message {} of {} is not as it was sent", i, end + 1));
        }
        must(refused || all_text({req.messages[end]}).starts_with(all_text({last.messages[end]})),
             "the last message of the request before is not as it was sent");
    }

    // Each `[unchanged: the same N bytes as this call brought K steps above]` says the truth.
    void check_lines(const Messages& messages) {
        constexpr std::string_view kLine = "[unchanged: the same ";
        for (std::size_t i = 0; i < messages.size(); ++i) {
            for (const auto& part : messages[i].parts) {
                const auto* r = std::get_if<ToolResult>(&part);
                if (r == nullptr) {
                    continue;
                }
                const std::string_view text = r->content;
                for (auto at = text.find(kLine); at != text.npos; at = text.find(kLine, at + 1)) {
                    auto rest = text.substr(at + kLine.size());
                    std::size_t bytes = 0;
                    rest.remove_prefix(static_cast<std::size_t>(
                        std::from_chars(rest.data(), rest.data() + rest.size(), bytes).ptr -
                        rest.data()));
                    std::size_t steps = 0;
                    constexpr std::string_view kSteps = " bytes as this call brought ";
                    if (rest.starts_with(kSteps)) {
                        rest.remove_prefix(kSteps.size());
                        (void)std::from_chars(rest.data(), rest.data() + rest.size(), steps);
                    }
                    must(points_at(messages, i, r->call_id, text.substr(0, at), bytes, steps),
                         std::format("{} points at {} bytes {} steps above that are not there",
                                     r->call_id,
                                     bytes,
                                     steps));
                }
            }
        }
    }

    [[nodiscard]] bool points_at(const Messages& messages,
                                 std::size_t at,
                                 const std::string& id,
                                 std::string_view before,
                                 std::size_t bytes,
                                 std::size_t steps) const {
        // In a batch, the call whose label came last: `[2 read]`.
        auto call = id;
        for (std::size_t n = 1; n <= kBatchMaxCalls; ++n) {
            const auto label = std::format("[{} ", n);
            if (before.starts_with(label) || before.contains("\n\n" + label)) {
                call = std::format("{}#{}", id, n);
            }
        }
        const auto was = brought_.find(call);
        if (was == brought_.end()) {
            return false;
        }
        const auto body = std::string_view(was->second);
        const auto told = body.substr(body.size() - std::min(body.size(), bytes));
        for (auto i = at + 1; i-- > 0;) {
            if (messages[i].role == lol::provider::Role::tool && steps == 0) {
                return std::ranges::any_of(messages[i].parts, [&](const auto& part) {
                    const auto* r = std::get_if<ToolResult>(&part);
                    return r != nullptr && r->content.contains(told);
                });
            }
            if (messages[i].role == lol::provider::Role::assistant) {
                if (steps == 0) {
                    return false;
                }
                --steps;
            }
        }
        return false;
    }

    void after_run(const RunResult& end) {
        using Status = RunResult::Status;
        note(std::format("the run ended: {} {}", static_cast<int>(end.status), end.report));
        must((end.status == Status::cancelled) == stopped_,
             "an Esc and nothing else ends a run as cancelled");
        must(agent_->spec().models == kModels, "the agent is left on another model");
        for (const auto& file : reported_) {
            must(end.report.contains(file), "the report on " + file + " is lost");
        }
        const bool finished = end.status == Status::done || end.status == Status::met;
        const auto text = all_text(agent_->history());
        auto unread = inbox_->drain();
        std::string waiting;
        for (const auto& mail : unread) {
            waiting += mail.text + "\n";
        }
        inbox_->put_back(std::move(unread));
        std::vector<std::string> taken;
        for (const auto& line : lines_) {
            const bool there = text.contains(line);
            const auto waits = times_in(waiting, line);
            must(there || waits > 0, line + " is lost");
            must(!there || waits == 0, line + " is in the conversation and still unread");
            must(waits <= 1, line + " is unread twice");
            if (waits == 0) {
                taken.push_back(line);
            }
            if (finished && there) {
                must(sent_.contains(line),
                     line + " was taken, and the run ended without an answer");
            }
        }
        must(agent_->user_lines() == taken, "the goal has other lines than the conversation");
        for (const auto& mail : mails_) {
            must(text.contains(mail) || waiting.contains(mail) || sent_.contains(mail),
                 mail + " is lost");
            must(!text.contains(mail) || !waiting.contains(mail), mail + " comes twice");
        }
        auto pending = reminders_->drain();
        for (const auto& news : news_) {
            must(text.contains(news) || sent_.contains(news) ||
                     std::ranges::contains(pending, news),
                 news + " is lost");
        }
        for (auto& news : pending) {
            reminders_->push(std::move(news));
        }
        must(agent_->usage().out == paid_ * 10, "what the replies took is not what was counted");
        // What the next request would send.
        lol::provider::Request next;
        next.model = "m";
        next.messages = agent_->history();
        if (!next.messages.empty() && next.messages.back().role == lol::provider::Role::assistant) {
            next.messages.push_back(user_message("next"));
        }
        if (const auto refusal = strict_refusal(next)) {
            must(false, "the history it leaves is refused: " + refusal->body);
        }
    }

    asio::io_context& io_;
    std::mt19937_64 dice_;
    std::shared_ptr<Mailbox> inbox_;
    std::shared_ptr<lol::tools::Reminders> reminders_;
    WalkModel model_;
    WalkTools tools_;
    WalkHandOver hand_over_;
    WalkJudge judge_model_;
    static inline const std::vector<std::string> kModels{"model-a", "model-b"};
    std::chrono::steady_clock::time_point clock_{std::chrono::hours{1}};
    std::size_t judged_ = 0;
    std::size_t reports_ = 0;
    std::vector<std::string> reported_; // the file each whole report of this run names
    Agent* agent_ = nullptr;
    std::int64_t window_ = 0;
    std::int64_t density_ = 1;
    std::size_t replies_ = 0; // left to answer at random
    std::int64_t paid_ = 0;
    std::size_t ids_ = 0;
    std::size_t edits_ = 0;
    std::set<std::string> touched_;              // directories, since the last request
    std::map<std::string, int> files_;           // path → version
    std::map<std::string, std::string> brought_; // call → what the tool gave back
    CountingObserver observer_;
    lol::provider::Request last_;                     // of the agent's own
    std::chrono::steady_clock::time_point last_at_{}; // when it went out
    int compactions_ = 0;                             // by then
    bool refused_ = false;                            // the last reply: no such content
    std::set<std::string> ran_;                       // calls
    std::vector<std::string> lines_;                  // the user's
    std::vector<std::string> mails_;                  // another agent's
    std::vector<std::string> news_;                   // reminders
    std::set<std::string> sent_;                      // of all three: in a request
    int beside_ = 0;                                  // background work not over yet
    bool stopped_ = false;                            // an Esc since the last clear_cancel()
    bool quiet_ = false;                              // nothing more comes from outside
    bool over_ = false;
    std::vector<std::string> trail_;
    std::vector<std::string> wrong_;
};

asio::awaitable<void> Walk::go() {
    const TempDir dir;
    fs::create_directories(dir.path() / ".git");
    for (int i = 0; i < 4; ++i) {
        dir.write(std::format("d{}/AGENTS.md", i), std::format("rule-d{}", i));
    }
    CommandLog commands;
    FakeShell shell;
    shell.on("git", 0, "");
    shell.on("command -v gh", 127, "");
    Goal goal("the goal");
    Judge judge(judge_model_, "judge-model", "{{goal}}\n{{done_when}}\n{{evidence}}");
    EvidenceCollector evidence(shell, dir.path(), "abc123");
    Judging judging{judge, evidence, commands};
    judging.judge_backoff = {};
    judging.end_wait = one_in(2) ? std::chrono::milliseconds{0} : std::chrono::hours{1};
    judging.now = [this] { return clock_; };
    if (one_in(2)) {
        judging.strongest = [] { return std::string("strong-model"); };
    }
    const bool judged = !one_in(3);
    Compactor compactor(model_, "summary-model", std::string(kSummaryPrompt));
    AgentSpec spec;
    spec.models = kModels;
    spec.system = "system";
    spec.waits_for_commands = !judged;
    spec.instructions = imports::InstructionSet::discover(imports::find_roots(dir.path(), {}));
    spec.look_hold = std::chrono::hours{1}; // only news ends it
    spec.cut_waits = {};                    // no clock
    density_ = static_cast<std::int64_t>(1 + pick(12));
    window_ = std::array<std::int64_t, 3>{0, 12'000, 200'000}.at(pick(3));
    if (one_in(4)) {
        spec.compact = {.mode = CompactPolicy::Mode::off, .percent = 0};
    } else if (one_in(3)) {
        spec.compact = {.mode = CompactPolicy::Mode::percent, .percent = 20};
    }
    Services services{model_,
                      tools_,
                      observer_,
                      dir.path(),
                      dir.path() / "tmp/lol",
                      inbox_,
                      &commands,
                      &compactor,
                      [&goal] { return goal.pins(); }};
    services.now = judging.now;
    services.wall_now = [this] {
        return std::chrono::system_clock::time_point{
            std::chrono::duration_cast<std::chrono::system_clock::duration>(
                clock_.time_since_epoch())};
    };
    services.hand_over = one_in(2) ? &hand_over_ : nullptr;
    Agent agent(co_await asio::this_coro::executor, spec, services);
    agent_ = &agent;
    for (auto runs = 2 + pick(4); runs > 0; --runs) {
        replies_ = pick(30);
        if (stopped_) {
            agent.clear_cancel();
            stopped_ = false;
        }
        const auto ask = std::format("ask-{}.", runs);
        note("run: " + ask);
        reported_.clear();
        after_run(co_await drive(agent, goal, ask, judged ? &judging : nullptr, observer_));
    }
    // Nothing more comes: the last run reads all there is, answers it and ends.
    quiet_ = true;
    while (beside_ > 0) {
        co_await give_way();
    }
    agent.clear_cancel();
    stopped_ = false;
    reported_.clear();
    note("the last run");
    const auto end =
        co_await drive(agent, goal, "the last ask", judged ? &judging : nullptr, observer_);
    after_run(end);
    must(end.status == (judged ? RunResult::Status::met : RunResult::Status::done),
         "the last run did not end: " + end.report);
    must(inbox_->empty(), "mail is left unread");
    agent_ = nullptr;
    over_ = true;
}

// Empty: nothing is wrong with this one.
std::string walk(std::uint64_t seed) {
    asio::io_context io;
    Walk one(io, seed);
    std::string threw;
    asio::co_spawn(io, one.go(), [&threw](const std::exception_ptr& e) {
        try {
            if (e) {
                std::rethrow_exception(e);
            }
        } catch (const std::exception& what) {
            threw = what.what();
        }
    });
    // It never waits for a clock: a run that sleeps waits for news that nobody will bring.
    while (!one.over() && threw.empty() && io.run_one_for(std::chrono::seconds{5}) > 0) {
    }
    std::string wrong = threw.empty() ? std::string{} : "it threw: " + threw + "\n";
    if (!one.over() && threw.empty()) {
        wrong += "it sleeps, and nothing will wake it\n";
    }
    for (const auto& what : one.wrong()) {
        wrong += what + "\n";
    }
    return wrong.empty() ? wrong
                         : std::format("LOL_WALK_SEED={}\n{}\n{}", seed, wrong, one.trail());
}

void walks(std::uint64_t first, std::uint64_t count) {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing else runs yet
    if (const char* only = std::getenv("LOL_WALK_SEED"); only != nullptr) {
        first = std::strtoull(only, nullptr, 10);
        count = 1;
    }
    int bad = 0;
    for (auto seed = first; seed < first + count && bad < 3; ++seed) {
        if (const auto wrong = walk(seed); !wrong.empty()) {
            ++bad;
            FAIL_CHECK(wrong);
        }
    }
}

} // namespace

TEST_CASE("walk: whatever comes and whenever, nothing is lost and every run ends",
          "[agent][loop][walk]") {
    walks(1, 60);
}

TEST_CASE("walk: the same, for a minute", "[agent][loop][walk][slow][nightly]") {
    walks(1'000, 300);
}
