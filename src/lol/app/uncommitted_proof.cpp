#include "lol/app/uncommitted_proof.hpp"

#include "lol/agent/user_work.hpp"
#include "lol/app/log.hpp"

#include <algorithm>
#include <exception>
#include <format>
#include <utility>

namespace lol::app {

namespace asio = boost::asio;

namespace {

bool passed_suite(const CheckList::Check& check) {
    return check.suite && check.exit == 0;
}

// A command that ran again has another number.
std::vector<std::string> results_of(const std::vector<CheckList::Check>& checks) {
    std::vector<std::string> out;
    out.reserve(checks.size());
    for (const auto& check : checks) {
        out.push_back(std::format("{} {} {}", check.as_of, check.exit, check.command));
    }
    return out;
}

} // namespace

asio::awaitable<std::expected<std::vector<std::string>, std::string>>
uncommitted_since(agent::Shell& shell, std::filesystem::path cwd, guards::UserWork had) {
    const auto now = co_await agent::record_user_work(shell, std::move(cwd));
    if (const auto& why = had.incomplete.empty() ? now.incomplete : had.incomplete; !why.empty()) {
        co_return std::unexpected(why);
    }
    const agent::OwnOutput own; // `lol -p … > out.txt`
    std::vector<std::string> files;
    for (const auto& file : now.files) {
        const auto* before = had.find(file.path);
        const bool as_it_was =
            before != nullptr && (!before->hash || !file.hash || before->hash == file.hash);
        if (!as_it_was && !own.holds(now.root / file.path)) {
            files.push_back(file.path);
        }
    }
    co_return files;
}

UncommittedProof::UncommittedProof(std::shared_ptr<RunFacts> facts,
                                   agent::Shell& shell,
                                   asio::any_io_executor pool,
                                   std::filesystem::path repo)
    : facts_(std::move(facts)), shell_(shell), pool_(std::move(pool)), repo_(std::move(repo)) {
}

asio::awaitable<bool> UncommittedProof::holds(std::optional<guards::UserWork> had) {
    const auto known = facts_->checks();
    if (repo_.empty() || !had || std::ranges::none_of(known, passed_suite) ||
        results_of(known) == asked_with_) {
        co_return false;
    }
    try {
        const auto checks = co_await checks_now(facts_, pool_);
        asked_with_ = results_of(checks);
        const auto told = facts_->check_rows();
        const bool green = std::ranges::any_of(checks, [](const auto& check) {
            return passed_suite(check) && check.standing.still == Still::holds;
        });
        if (!green || !told.failed.empty() || !told.unknown.empty()) {
            co_return false;
        }
        const auto files = co_await uncommitted_since(shell_, repo_, std::move(*had));
        co_return files && !files->empty();
    } catch (const std::exception& e) { // an Esc too: the loop sees it next
        log::warn("is the work proven and uncommitted: {}", e.what());
    }
    co_return false;
}

} // namespace lol::app
