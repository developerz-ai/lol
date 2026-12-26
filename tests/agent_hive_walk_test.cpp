// Seeded walks through the life of a hive: main spawns, follows up, writes to, stops and presses
// Esc on its agents in any order, while their model answers, hangs, fails or edits, and git takes
// its time. Whatever happened, at the end every call was answered, every run of an agent brought
// one report, every message was read or handed back, nobody holds a file, and two agents never
// had one file at the same time.
//
// `LOL_WALK_SEED=<n>` runs just that one. On one thread a seed is one walk; on four the same steps
// meet in another order each time (the sanitizers' part).

#include "lol/agent/subagents.hpp"

#include "support/agent_fakes.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace lol::agent;
using namespace lol::agent::test;
using lol::provider::ToolCall;

asio::awaitable<void> give_way(std::size_t times = 1) {
    for (; times > 0; --times) {
        co_await asio::post(co_await asio::this_coro::executor, asio::use_awaitable);
    }
}

class AnyModel final : public ModelResolver {
public:
    [[nodiscard]] std::expected<std::string, std::string>
    resolve(std::string_view ref) const override {
        return std::string(ref);
    }
};

class HiveWalk {
public:
    HiveWalk(const asio::any_io_executor& io, std::uint64_t seed)
        : io_(io), dice_(seed), model_(*this), tools_(*this), shell_(*this) {}

    asio::awaitable<void> go();

    [[nodiscard]] bool over() const { return over_; }

    [[nodiscard]] std::string wrong() const {
        const std::scoped_lock lock(mu_);
        std::string out;
        for (const auto& what : wrong_) {
            out += what + "\n";
        }
        return out;
    }

    [[nodiscard]] std::string trail() const {
        const std::scoped_lock lock(mu_);
        std::string out;
        for (const auto& step : trail_) {
            out += step + "\n";
        }
        return out;
    }

private:
    std::size_t pick(std::size_t n) {
        const std::scoped_lock lock(mu_);
        return dice_() % n;
    }

    bool one_in(std::size_t n) { return pick(n) == 0; }

    void note(std::string step) {
        const std::scoped_lock lock(mu_);
        trail_.push_back(std::move(step));
    }

    void must(bool holds, std::string_view what) {
        if (!holds) {
            const std::scoped_lock lock(mu_);
            wrong_.push_back(std::format("{} (after step {})", what, trail_.size()));
            trail_.push_back(std::format("WRONG: {}", what));
        }
    }

    // ---- what the agents do --------------------------------------------------------------------

    struct AgentModel final : Model {
        explicit AgentModel(HiveWalk& w) : walk(w) {}

        asio::awaitable<std::expected<Message, lol::provider::Error>>
        stream(const lol::provider::Request& req, lol::provider::EventSink& /*sink*/) override {
            if (const auto refusal = strict_refusal(req)) {
                walk.must(false, "a vendor refuses the request: " + refusal->body);
            }
            walk.heard(all_text(req.messages));
            co_await give_way(1 + walk.pick(4));
            co_return co_await walk.answer(req.agent, req.messages.size());
        }

        asio::awaitable<ModelLimits> limits(std::string /*model*/) override {
            co_await give_way(walk.pick(3));
            co_return ModelLimits{};
        }

        HiveWalk& walk;
    };

    asio::awaitable<std::expected<Message, lol::provider::Error>> answer(std::string agent,
                                                                         std::size_t messages) {
        const auto what = quiet_ || messages > 24 ? 0 : pick(12);
        if (what < 4) {
            co_return say("Status: done");
        }
        if (what < 5) {
            co_return std::unexpected(fake_error(400, "no such thing"));
        }
        if (what < 6 && one_in(2)) { // it hangs until somebody stops it
            note(agent + " hangs");
            asio::steady_timer timer(co_await asio::this_coro::executor, std::chrono::hours{1});
            hung(agent);
            co_await timer.async_wait(asio::use_awaitable);
        }
        std::vector<ToolCall> cs;
        for (auto n = 1 + pick(2); n > 0; --n) {
            auto id = std::format("c{}", ++calls_);
            switch (pick(4)) {
            case 0:
                cs.push_back(call(std::move(id), "read", {{"path", "a.cpp"}}));
                break;
            case 1:
                cs.push_back(
                    call(std::move(id),
                         "send",
                         {{"to", one_in(2) ? "main" : "all"}, {"text", fresh_word("said")}}));
                break;
            default:
                cs.push_back(call(std::move(id), "edit", {{"path", "f.cpp"}}));
                break;
            }
        }
        co_return calls(std::move(cs));
    }

    // Main sees an agent hang after a while, and stops it.
    void hung(const std::string& agent) {
        ++open_;
        asio::co_spawn(
            io_,
            [](HiveWalk& w, std::string name) -> asio::awaitable<void> {
                co_await give_way(20);
                w.note("main stops " + name);
                (void)co_await w.ask({{"id", name}, {"stop", true}});
                --w.open_;
            }(*this, agent),
            asio::detached);
    }

    // One agent at work in one file.
    class Editing {
    public:
        Editing(HiveWalk& w, std::string path, const std::string& agent)
            : walk_(w), path_(std::move(path)) {
            walk_.enter(path_, agent);
        }

        Editing(const Editing&) = delete;
        Editing& operator=(const Editing&) = delete;
        Editing(Editing&&) = delete;
        Editing& operator=(Editing&&) = delete;

        ~Editing() { walk_.leave(path_); }

    private:
        HiveWalk& walk_;
        std::string path_;
    };

    struct AgentTools final : Toolbox {
        explicit AgentTools(HiveWalk& w) : walk(w) {}

        [[nodiscard]] std::vector<lol::provider::ToolDef> defs() const override {
            std::vector<lol::provider::ToolDef> out;
            for (const auto* name : {"edit", "read"}) {
                out.push_back({name, "", boost::json::object{{"type", "object"}}});
            }
            return out;
        }

        [[nodiscard]] bool parallel_safe(const ToolCall& c) const override {
            return c.name == "read";
        }

        asio::awaitable<CallOutcome> call(const ToolCall& c, const CallContext& ctx) override {
            const std::string agent(ctx.agent);
            const auto set = walk.set_of(agent);
            if (c.name != "edit" || set.empty()) {
                co_await give_way();
                co_return CallOutcome{ok(c, "1: code")};
            }
            const bool whole = set.ends_with("**");
            const auto dir = whole ? set.substr(0, set.size() - 2) : std::string{};
            auto path = whole ? dir + "x.cpp" : set;
            auto allowed = walk.ownership_->authorize(agent, path);
            if (whole &&
                !allowed) { // claimed as a file, first: the rest of the directory is its own
                walk.must(allowed.error().starts_with(path + " is owned by worker:" + path),
                          agent + " is refused a file nobody claimed first: " + allowed.error());
                path = dir + "y.cpp";
                allowed = walk.ownership_->authorize(agent, path);
            }
            walk.must(allowed.has_value(), agent + " lost its files while it runs");
            const Editing editing(walk, path, agent); // over too when the edit is stopped midway
            co_await give_way(1 + walk.pick(3));
            co_return CallOutcome{ok(c, "ok: 1 edits")};
        }

        HiveWalk& walk;
    };

    void enter(const std::string& path, const std::string& agent) {
        std::string other;
        {
            const std::scoped_lock lock(mu_);
            other = std::exchange(editing_[path], agent);
        }
        must(other.empty(), std::format("{} and {} edit {} at once", agent, other, path));
    }

    void leave(const std::string& path) {
        const std::scoped_lock lock(mu_);
        editing_[path].clear();
    }

    // git, which takes its time.
    struct SlowGit final : Shell {
        explicit SlowGit(HiveWalk& w) : walk(w) {}

        asio::awaitable<std::expected<ShellResult, std::string>> run(std::string command,
                                                                     fs::path cwd) override {
            co_await give_way(walk.pick(6));
            if (command.starts_with("git rev-parse --show-toplevel")) {
                co_return ShellResult{0, cwd.string() + "\n"};
            }
            co_return ShellResult{command.starts_with("git status") ? 0 : 1, ""};
        }

        HiveWalk& walk;
    };

    // ---- main ----------------------------------------------------------------------------------

    // A word that nothing else says, to find it again.
    std::string fresh_word(std::string_view kind) { return std::format("{}-{}.", kind, ++words_); }

    // As main's calls go: through its tool set.
    asio::awaitable<lol::provider::ToolResult> ask(boost::json::object args) {
        FakeTools none;
        ToolSet tools(none, {hive_->task_tool()});
        co_return (co_await tools.call(call(std::format("t{}", ++calls_), "task", std::move(args)),
                                       CallContext{.agent = "main", .cwd = {}}))
            .result;
    }

    // One call of main's, beside whatever else it does.
    void order(boost::json::object args) {
        ++open_;
        asio::co_spawn(
            io_,
            [](HiveWalk& w, boost::json::object a) -> asio::awaitable<void> {
                const auto shown = boost::json::serialize(a);
                w.note("main: task " + shown);
                const auto said = co_await w.ask(std::move(a));
                w.note(std::format("main: task {} -> {}", shown, said.content));
                w.answered(shown, said);
                --w.open_;
            }(*this, std::move(args)),
            asio::detached);
    }

    void answered(std::string_view asked, const lol::provider::ToolResult& said) {
        const std::string_view text = said.content;
        const std::scoped_lock lock(mu_);
        if (text.starts_with("started agent ")) {
            ++started_;
        } else if (text.starts_with("delivered ")) {
            const auto from = asked.find("told-");
            delivered_.insert(std::string(asked.substr(from, asked.find('.', from) + 1 - from)));
        }
        reports_ += text;
        reports_ += '\n';
    }

    static constexpr std::array<const char*, 7> kNames{"worker:src/a",
                                                       "worker:src/b",
                                                       "worker:src/c",
                                                       "worker:src/d",
                                                       "worker:src/a:1",
                                                       "worker:src/a/x.cpp",
                                                       "explore:auth"};

    // The set an agent of this name claims: `worker:src/a` holds `src/a/**`.
    static std::string set_of(std::string_view agent) {
        constexpr std::string_view kWorker = "worker:src/";
        if (!agent.starts_with(kWorker)) {
            return {};
        }
        auto label = agent.substr(kWorker.size());
        label = label.substr(0, label.find(':')); // the second of that name
        return label.contains('.') ? std::format("src/{}", label) : std::format("src/{}/**", label);
    }

    // What main hears: reports, and words of its agents.
    void read_mail() {
        for (const auto& mail : main_box_->drain()) {
            note(std::format("main reads from {}: {}", mail.from, mail.text));
            const std::scoped_lock lock(mu_);
            mailed_ += mail.text.starts_with("finished (") || mail.text.starts_with("stopped early")
                           ? 1U
                           : 0U;
            reports_ += mail.text;
            reports_ += '\n';
        }
    }

    void heard(const std::string& text) {
        const std::scoped_lock lock(mu_);
        std::erase_if(delivered_, [&](const auto& word) { return text.contains(word); });
        for (auto at = text.find("told-"); at != std::string::npos;
             at = text.find("told-", at + 1)) {
            read_.insert(text.substr(at, text.find('.', at) + 1 - at));
        }
    }

    void step() {
        static constexpr std::array<std::string_view, 5> kSets{
            "src/a/**", "src/b/**", "src/a/x.cpp", "src/c/**", "src/d/**"};
        const std::string name(kNames.at(pick(kNames.size())));
        const auto what = pick(20);
        if (what < 7) {
            boost::json::object args{{"prompt", "auth"}, {"background", !one_in(4)}};
            if (one_in(5)) {
                args["role"] = "explore";
            } else {
                args["files_owned"] = boost::json::array{kSets.at(pick(kSets.size()))};
            }
            order(std::move(args));
        } else if (what < 14) {
            order({{"id", name}, {"prompt", fresh_word("told")}, {"background", !one_in(4)}});
        } else if (what < 17) {
            order({{"id", name}, {"stop", true}});
        } else if (what < 18) {
            note("main: Esc");
            hive_->cancel_all();
        } else if (open_ == 0) {
            // Between its calls, as main does. Read under one that waits for news (its third word
            // to a silent agent), the news would be gone, and that call out for all of kNewsWait.
            read_mail();
        }
    }

    // Outlives the threads: what an agent spills is written beside the walk, maybe after its end.
    TempDir dir_;
    asio::any_io_executor io_;
    mutable std::mutex mu_;
    std::mt19937_64 dice_;
    AgentModel model_;
    AgentTools tools_;
    SlowGit shell_;
    Ownership* ownership_ = nullptr;
    std::shared_ptr<Hive> hive_;
    std::shared_ptr<Mailbox> main_box_;
    std::atomic<std::size_t> calls_{0};
    std::atomic<std::size_t> words_{0};
    std::atomic<int> open_{0}; // main's calls without an answer yet
    std::atomic<bool> quiet_{false};
    std::atomic<bool> over_{false};
    std::map<std::string, std::string> editing_; // path → who
    std::size_t started_ = 0;                    // runs whose report comes as mail
    std::size_t mailed_ = 0;                     // of those reports, the ones main got
    std::set<std::string> delivered_;            // words told to an agent that it has not read
    std::set<std::string> read_;                 // and those one has
    std::string reports_;                        // all that main was told
    std::vector<std::string> trail_;
    std::vector<std::string> wrong_;
};

asio::awaitable<void> HiveWalk::go() {
    RecordingObserver observer;
    PostOffice post{observer};
    Ownership ownership{dir_.path()};
    const AnyModel resolver;
    StaffBoard staff{Staff::all("m"), resolver, [](const Staff&, bool) {
                         return std::expected<void, std::string>{};
                     }};
    HiveSetup setup;
    setup.width = 1 + pick(4);
    setup.brief_template = "{{role}} {{why}} {{files_owned}} {{roster}} {{worktree}} "
                           "{{environment}} {{project_instructions}} {{skills_index}}";
    ownership_ = &ownership;
    main_box_ = post.join("main");
    hive_ = Hive::create(io_,
                         HiveDeps{.model = model_,
                                  .tools = tools_,
                                  .observer = observer,
                                  .shell = shell_,
                                  .post = post,
                                  .ownership = ownership,
                                  .staff = staff,
                                  .resolver = resolver,
                                  .roles = {},
                                  .cwd = dir_.path(),
                                  .scratch_dir = dir_.path() / "tmp/lol"},
                         setup);
    for (auto steps = 10 + pick(40); steps > 0; --steps) {
        step();
        co_await give_way(pick(12));
    }
    // A foreground call goes on once there is word for main; what hangs is stopped by `hung`.
    while (open_ > 0 || main_box_->expected() > 0) {
        co_await give_way();
    }
    read_mail();
    must(started_ == mailed_,
         std::format("{} runs went to the background, {} reports came", started_, mailed_));
    must(hive_->running() == 0, "an agent still runs");
    must(ownership.roster("") == "none", "files are still held: " + ownership.roster(""));
    must(post.names() == std::vector<std::string>{"main"}, "an agent that rests still gets mail");
    // Whoever is known goes on with a follow-up, whatever happened to it. It reads then what it had
    // taken in as an Esc stopped it.
    quiet_ = true;
    for (const std::string name : kNames) {
        const auto word = fresh_word("told");
        const auto said = co_await ask({{"id", name}, {"prompt", word}});
        note(std::format("the last follow-up to {}: {}", name, said.content));
        if (said.content.starts_with("no agent ")) {
            continue; // never spawned
        }
        must(!said.is_error && said.content.contains("Status: done"),
             std::string(name) + " does not go on: " + said.content);
        const std::scoped_lock lock(mu_);
        if (!read_.contains(word)) {
            wrong_.push_back(std::string(name) + " never read its follow-up");
        }
    }
    read_mail();
    std::set<std::string> lost;
    {
        const std::scoped_lock lock(mu_);
        lost = delivered_;
        std::erase_if(lost, [&](const auto& word) {
            return read_.contains(word) || reports_.contains(word);
        });
    }
    for (const auto& word : lost) {
        must(false, word + " was delivered, and neither read nor handed back");
    }
    co_await hive_->shutdown();
    hive_.reset();
    over_ = true;
}

std::string hive_walk(std::uint64_t seed, int threads) {
    asio::io_context io;
    HiveWalk one(io.get_executor(), seed);
    std::string threw;
    std::atomic<bool> ended{false};
    asio::co_spawn(io, one.go(), [&](const std::exception_ptr& e) {
        try {
            if (e) {
                std::rethrow_exception(e);
            }
        } catch (const std::exception& what) {
            threw = what.what();
        }
        ended = true;
        io.stop(); // an agent that hung holds a timer
    });
    std::vector<std::thread> pool;
    for (int i = 1; i < threads; ++i) {
        pool.emplace_back([&io] { io.run_for(std::chrono::seconds{20}); });
    }
    io.run_for(std::chrono::seconds{20});
    for (auto& t : pool) {
        t.join();
    }
    const auto wrong = (threw.empty() ? std::string{} : "it threw: " + threw + "\n") +
                       (ended ? std::string{} : "it hangs\n") + one.wrong();
    return wrong.empty() ? wrong
                         : std::format("LOL_WALK_SEED={}\n{}\n{}", seed, wrong, one.trail());
}

void hive_walks(std::uint64_t first, std::uint64_t count, int threads) {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing else runs yet
    if (const char* only = std::getenv("LOL_WALK_SEED"); only != nullptr) {
        first = std::strtoull(only, nullptr, 10);
        count = 1;
    }
    int bad = 0;
    for (auto seed = first; seed < first + count && bad < 3; ++seed) {
        if (const auto wrong = hive_walk(seed, threads); !wrong.empty()) {
            ++bad;
            FAIL_CHECK(wrong);
        }
    }
}

} // namespace

TEST_CASE("walk: a hive in any order: one report a run, no file held twice, no word lost",
          "[agent][hive][walk]") {
    hive_walks(1, 40, 1);
}

TEST_CASE("walk: the same hive on four threads", "[agent][hive][walk][concurrency]") {
    hive_walks(1, 15, 4);
}

TEST_CASE("walk: a hive in any order, for a minute", "[agent][hive][walk][slow][nightly]") {
    hive_walks(1'000, 800, 1);
}
