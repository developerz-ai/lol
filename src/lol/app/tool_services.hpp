#pragma once

// What the tools borrow from the app besides the network (tools::Services): the skills index, the
// machine-wide heavy queue and the cheap-model pass over a web page.

#include "lol/agent/imports.hpp"
#include "lol/agent/ports.hpp"
#include "lol/prompt/library.hpp"
#include "lol/store/db.hpp"
#include "lol/tools/heavy.hpp"
#include "lol/tools/skill.hpp"
#include "lol/tools/web/summarizer.hpp"

#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::app {

// The skills the prompt's index lists, project > user > built-in, read when asked for.
// Any thread: agents look skills up while use() swaps in a new catalog.
class SkillIndex final : public tools::SkillSource {
public:
    // `library` outlives the index.
    SkillIndex(agent::imports::SkillCatalog skills, const prompt::Library& library)
        : skills_(std::make_shared<const agent::imports::SkillCatalog>(std::move(skills)))
        , library_(library) {}

    [[nodiscard]] std::optional<tools::SkillBody> find(std::string_view name) const override;
    [[nodiscard]] std::vector<std::string> names() const override;

    // The skills read again (08 § When a change takes effect): every lookup from here on.
    void use(agent::imports::SkillCatalog skills);

private:
    [[nodiscard]] std::shared_ptr<const agent::imports::SkillCatalog> skills() const;

    mutable std::mutex mutex_; // guards skills_
    std::shared_ptr<const agent::imports::SkillCatalog> skills_;
    const prompt::Library& library_;
};

// store::heavy as the bash tool sees it. A lease keeps the connection alive, so one a background
// command still holds may outlive the gate.
class HeavyQueue final : public tools::HeavyGate {
public:
    // `db`: lol.db, opened on a connection of its own by the first heavy command. `slots`: how many
    // heavy commands this machine runs at once; `small_slots`: how many single-file test runs, in a
    // pool of their own. `retry`: between two looks at the queue; `busy_wait`: for another
    // process's lock on lol.db (tests pass less of both).
    HeavyQueue(std::filesystem::path db,
               std::string repo,
               int slots,
               int small_slots,
               std::chrono::milliseconds retry = std::chrono::seconds{2},
               std::chrono::milliseconds busy_wait = store::Db::kBusyWait);

    [[nodiscard]] boost::asio::awaitable<
        std::expected<std::unique_ptr<tools::HeavyLease>, std::string>>
    acquire(std::string label, tools::OnHeavyWait waits) override;
    [[nodiscard]] boost::asio::awaitable<
        std::expected<std::unique_ptr<tools::HeavyLease>, std::string>>
    acquire_small(std::string label, tools::OnHeavyWait waits) override;

private:
    // A place in `pool`'s FIFO, then a slot once fewer than `slots` of that pool run. `waits` is
    // told when the second try finds none either: a wait that is over by then is nobody's news.
    [[nodiscard]] boost::asio::awaitable<
        std::expected<std::unique_ptr<tools::HeavyLease>, std::string>>
    wait_in(std::string_view pool, int slots, std::string label, tools::OnHeavyWait waits);

    struct Ledger {
        Ledger(std::filesystem::path p, std::chrono::milliseconds wait)
            : path(std::move(p)), busy_wait(wait) {}

        // The connection, opened at the first call. With `mutex` held.
        [[nodiscard]] std::expected<store::Db*, store::Error> open();

        std::mutex mutex; // a Db is one thread at a time
        std::filesystem::path path;
        std::chrono::milliseconds busy_wait;
        std::optional<store::Db> db;
        bool told = false; // the log knows that a newer lol took lol.db over
    };

    class Lease;

    std::shared_ptr<Ledger> ledger_;
    std::string repo_;
    int slots_;
    int small_slots_;
    std::chrono::milliseconds retry_;
};

// The commands a CLAUDE.md `## Commands` block calls the gate (`bin/check   # THE gate`): heavy
// whatever their name says (contracts § 8).
[[nodiscard]] std::vector<std::string> gate_commands(std::string_view instructions);

// `web {question}`: the explore role's model reads the page, the main context only the answer.
class PageReader final : public tools::Summarizer {
public:
    // `template_text` = prompts/web.md; `model` names the model at the time of each call.
    PageReader(agent::Model& provider,
               std::function<std::string()> model,
               std::string template_text)
        : provider_(provider), model_(std::move(model)), template_(std::move(template_text)) {}

    [[nodiscard]] boost::asio::awaitable<std::expected<std::string, std::string>>
    answer(std::string_view question, std::string_view page) override;

private:
    agent::Model& provider_;
    std::function<std::string()> model_;
    std::string template_;
};

} // namespace lol::app
