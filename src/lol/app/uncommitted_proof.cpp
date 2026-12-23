#include "lol/app/uncommitted_proof.hpp"

#include "lol/agent/user_work.hpp"
#include "lol/app/log.hpp"

#include <algorithm>
#include <exception>
#include <utility>

namespace lol::app {

namespace asio = boost::asio;

namespace {

bool passed_suite(const CheckList::Check& check) {
    return check.suite && check.exit == 0;
}

bool all_green(const std::vector<CheckList::Check>& checks) {
    bool suite = false;
    for (const auto& check : checks) {
        if (check.standing.still == Still::changed || check.exit == 126 || check.exit == 127) {
            continue; // of older files, or the shell found no such program: it says nothing
        }
        if (check.exit != 0 || check.standing.still == Still::unknown) {
            return false;
        }
        suite = suite || check.suite;
    }
    return suite;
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

asio::awaitable<bool> proven_uncommitted(std::shared_ptr<RunFacts> facts,
                                         agent::Shell& shell,
                                         asio::any_io_executor pool,
                                         std::filesystem::path repo,
                                         std::optional<guards::UserWork> had) {
    // What memory knows first: this is asked again and again.
    if (repo.empty() || !had || std::ranges::none_of(facts->checks(), passed_suite)) {
        co_return false;
    }
    try {
        const auto files = co_await uncommitted_since(shell, std::move(repo), std::move(*had));
        if (!files || files->empty()) {
            co_return false;
        }
        const auto checks = co_await checks_now(std::move(facts), std::move(pool));
        co_return all_green(checks);
    } catch (const std::exception& e) { // an Esc too: the loop sees it next
        log::warn("is the work proven and uncommitted: {}", e.what());
    }
    co_return false;
}

} // namespace lol::app
