#include "lol/app/tool_services.hpp"

#include "lol/agent/history.hpp"
#include "lol/app/log.hpp"
#include "lol/prompt/render.hpp"
#include "lol/provider/events.hpp"
#include "lol/store/clock.hpp"
#include "lol/store/heavy.hpp"
#include "lol/tools/fs.hpp"

#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <optional>
#include <utility>

namespace lol::app {

namespace asio = boost::asio;

std::shared_ptr<const agent::imports::SkillCatalog> SkillIndex::skills() const {
    const std::scoped_lock lock(mutex_);
    return skills_;
}

void SkillIndex::use(agent::imports::SkillCatalog skills) {
    auto made = std::make_shared<const agent::imports::SkillCatalog>(std::move(skills));
    const std::scoped_lock lock(mutex_);
    skills_ = std::move(made);
}

std::optional<tools::SkillBody> SkillIndex::find(std::string_view name) const {
    const auto catalog = skills();
    const auto* skill = catalog->find(name);
    if (skill == nullptr) {
        return std::nullopt;
    }
    if (skill->builtin) {
        const auto text = library_.get(skill->path);
        return text ? std::optional{tools::SkillBody{.text = std::string{*text}, .dir = {}}}
                    : std::nullopt;
    }
    auto text = tools::read_file(skill->path, agent::imports::kMaxInlineFile);
    if (!text) {
        return std::nullopt; // gone or too big since the index was built
    }
    return tools::SkillBody{.text = std::move(*text),
                            .dir = std::filesystem::path{skill->path}.parent_path()};
}

std::vector<std::string> SkillIndex::names() const {
    const auto catalog = skills();
    std::vector<std::string> out;
    out.reserve(catalog->skills.size());
    for (const auto& skill : catalog->skills) {
        out.push_back(skill.name);
    }
    return out;
}

class HeavyQueue::Lease final : public tools::HeavyLease {
public:
    // Without a slot: the command runs, and counts for nobody.
    Lease(std::shared_ptr<Ledger> ledger, std::optional<store::heavy::Slot> slot)
        : ledger_(std::move(ledger)), slot_(std::move(slot)) {}

    Lease(const Lease&) = delete;
    Lease& operator=(const Lease&) = delete;
    Lease(Lease&&) = delete;
    Lease& operator=(Lease&&) = delete;

    ~Lease() override {
        const std::scoped_lock lock(ledger_->mutex);
        slot_.reset();
    }

private:
    std::shared_ptr<Ledger> ledger_;
    std::optional<store::heavy::Slot> slot_;
};

std::expected<store::Db*, store::Error> HeavyQueue::Ledger::open() {
    if (!db) {
        auto opened = store::Db::open(path, busy_wait);
        if (!opened) {
            return std::unexpected(std::move(opened.error()));
        }
        db.emplace(std::move(*opened));
    }
    return &*db;
}

HeavyQueue::HeavyQueue(std::filesystem::path db,
                       std::string repo,
                       int slots,
                       int small_slots,
                       std::chrono::milliseconds retry,
                       std::chrono::milliseconds busy_wait)
    : ledger_(std::make_shared<Ledger>(std::move(db), busy_wait))
    , repo_(std::move(repo))
    , slots_(slots)
    , small_slots_(small_slots)
    , retry_(retry) {
}

namespace {

// What it cannot read of the queue it leaves out: the command waits all the same.
tools::HeavyWait waits_for(store::heavy::Ticket& ticket) {
    tools::HeavyWait out{.ahead = ticket.ahead().value_or(0)};
    if (auto held = ticket.held_by(); held && *held) {
        out.holder = std::move((*held)->cmd);
        out.repo = std::move((*held)->repo);
    }
    return out;
}

} // namespace

asio::awaitable<std::expected<std::unique_ptr<tools::HeavyLease>, std::string>>
HeavyQueue::acquire(std::string label, tools::OnHeavyWait waits) {
    return wait_in(store::heavy::kHeavyPool, slots_, std::move(label), std::move(waits));
}

asio::awaitable<std::expected<std::unique_ptr<tools::HeavyLease>, std::string>>
HeavyQueue::acquire_small(std::string label, tools::OnHeavyWait waits) {
    return wait_in(store::heavy::kSmallPool, small_slots_, std::move(label), std::move(waits));
}

asio::awaitable<std::expected<std::unique_ptr<tools::HeavyLease>, std::string>>
HeavyQueue::wait_in(std::string_view pool, int slots, std::string label, tools::OnHeavyWait waits) {
    // The place in the queue, left under the lock however the wait ends (Esc included).
    struct Place {
        std::shared_ptr<Ledger> ledger;
        std::optional<store::heavy::Ticket> ticket;

        explicit Place(std::shared_ptr<Ledger> l) : ledger(std::move(l)) {}

        Place(const Place&) = delete;
        Place& operator=(const Place&) = delete;
        Place(Place&&) = delete;
        Place& operator=(Place&&) = delete;

        ~Place() {
            const std::scoped_lock lock(ledger->mutex);
            ticket.reset();
        }
    } place{ledger_};

    // Another lol holding lol.db's write lock (a save, a rare VACUUM) is a wait like a full queue:
    // tried again on the next poll, never the end of the command.
    const auto busy = [](const store::Error& e) { return e.code == store::Code::busy; };
    asio::steady_timer timer(co_await asio::this_coro::executor);
    for (int full = 0;;) { // tries that found no slot free
        std::optional<tools::HeavyWait> told;
        {
            const std::scoped_lock lock(ledger_->mutex);
            auto db = ledger_->open();
            if (!db && db.error().code == store::Code::newer_schema) {
                // lol was updated while this one works. Its queue is not ours to read any more,
                // and no reason to build nothing until a restart.
                if (!std::exchange(ledger_->told, true)) {
                    log::warn("heavy commands run without a slot: {}", db.error().message);
                }
                co_return std::make_unique<Lease>(ledger_, std::nullopt);
            }
            if (!db && !busy(db.error())) {
                co_return std::unexpected(db.error().message);
            }
            if (db && !place.ticket) {
                auto queued = store::heavy::Ticket::enqueue(
                    **db,
                    {.repo = repo_, .cmd = label, .pool = std::string{pool}},
                    slots,
                    std::chrono::system_clock::now());
                if (!queued && !busy(queued.error())) {
                    co_return std::unexpected(queued.error().message);
                }
                if (queued) {
                    place.ticket.emplace(std::move(*queued));
                }
            }
            if (place.ticket) {
                auto taken = place.ticket->try_take(std::chrono::system_clock::now());
                if (!taken && !busy(taken.error())) {
                    co_return std::unexpected(taken.error().message);
                }
                if (taken) {
                    if (auto& slot = *taken; slot.has_value()) {
                        co_return std::make_unique<Lease>(ledger_, std::move(*slot));
                    }
                    if (++full == 2 && waits) {
                        told = waits_for(*place.ticket);
                    }
                }
            }
        }
        if (told) {
            waits(*told);
        }
        timer.expires_after(retry_);
        co_await timer.async_wait(asio::use_awaitable);
    }
}

std::vector<std::string> gate_commands(std::string_view instructions) {
    const auto trim = [](std::string_view s) {
        const auto from = s.find_first_not_of(" \t\r`");
        return from == std::string_view::npos
                   ? std::string_view{}
                   : s.substr(from, s.find_last_not_of(" \t\r`") - from + 1);
    };
    std::vector<std::string> gates;
    bool in_commands = false;
    while (!instructions.empty()) {
        const auto line = instructions.substr(0, instructions.find('\n'));
        instructions.remove_prefix(std::min(instructions.size(), line.size() + 1));
        if (line.starts_with("## ") || line.starts_with("# ")) {
            in_commands = line.contains("Commands");
            continue;
        }
        const auto hash = line.find(" #");
        if (!in_commands || hash == std::string_view::npos) {
            continue;
        }
        std::string note{line.substr(hash + 2)};
        std::ranges::transform(
            note, note.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (!note.contains("gate")) {
            continue;
        }
        auto command = line.substr(0, hash);
        command = trim(command.substr(0, command.find_first_of("<["))); // `bin/check <paths>`
        if (!command.empty() && !std::ranges::contains(gates, command)) {
            gates.emplace_back(command);
        }
    }
    return gates;
}

asio::awaitable<std::expected<std::string, std::string>>
PageReader::answer(std::string_view question, std::string_view page) {
    constexpr std::size_t kRead = 200UZ * 1024; // about 50k tokens
    const auto read = tools::utf8_prefix(page, kRead);
    const std::array vars{prompt::Var{"question", question}, prompt::Var{"page", read}};
    auto text = prompt::render(template_, vars);
    if (!text) {
        co_return std::unexpected("prompts/web.md: " + text.error().message);
    }
    provider::Request request;
    request.model = model_();
    request.messages.push_back(agent::user_message(std::move(*text)));
    request.reasoning = provider::Reasoning::low; // it finds and copies; the room is the answer's
    provider::NullSink sink;
    auto reply = co_await provider_.stream(request, sink);
    if (!reply) {
        co_return std::unexpected(provider::describe(reply.error()));
    }
    auto answer = provider::text_of(*reply);
    if (answer.empty()) {
        co_return std::unexpected("the model returned no text");
    }
    if (read.size() < page.size()) {
        answer += std::format("\n[only the first {} KB of {} KB were read: grep the saved file for "
                              "what is missing]",
                              read.size() / 1024,
                              page.size() / 1024);
    }
    co_return answer;
}

} // namespace lol::app
