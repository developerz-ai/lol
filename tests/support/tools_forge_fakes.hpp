#pragma once

// A scripted `gh`: rules map argv substrings to canned outputs (recorded-shaped JSON from
// tests/fixtures/gh), every call is recorded, and an unmatched call fails loudly.

#include "lol/tools/forge/gh.hpp"
#include "lol/tools/forge/verdict.hpp"

#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <chrono>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::test {

inline std::string gh_fixture(std::string_view name) {
    const auto path = std::filesystem::path(LOL_SOURCE_DIR) / "tests" / "fixtures" / "gh" / name;
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

class FakeGhRunner final : public tools::forge::GhRunner {
public:
    using Output = tools::forge::GhOutput;

    FakeGhRunner() {
        state().now = [] { return *tools::forge::parse_time("2026-12-14T10:05:00Z"); };
    }

    FakeGhRunner(const FakeGhRunner&) = delete;
    FakeGhRunner& operator=(const FakeGhRunner&) = delete;
    FakeGhRunner(FakeGhRunner&&) = delete;
    FakeGhRunner& operator=(FakeGhRunner&&) = delete;

    ~FakeGhRunner() override { state().stop_waits(); }

    // Every needle must occur in the space-joined argv (substrings: "merge" also matches
    // "mergeCommit", so name a command as one phrase, e.g. "pr merge 12"). Calling `on` again with
    // the same needles queues another output: they are served in order, the last one repeats.
    void on(std::vector<std::string> needles, Output out) {
        for (auto& r : rules_) {
            if (r.needles == needles) {
                r.outputs.push_back(std::move(out));
                return;
            }
        }
        rules_.push_back(Rule{.needles = std::move(needles), .outputs = {std::move(out)}});
    }

    // Answers these needles with `out` alone, in place of whatever was queued for them.
    void reset(const std::vector<std::string>& needles, Output out) {
        std::erase_if(rules_, [&](const Rule& r) { return r.needles == needles; });
        on(needles, std::move(out));
    }

    void on_json(std::vector<std::string> needles, std::string json, int exit_code = 0) {
        on(std::move(needles), Output{.exit_code = exit_code, .out = std::move(json), .err = {}});
    }

    [[nodiscard]] std::size_t count(std::string_view needle) const {
        std::size_t n = 0;
        for (const auto& c : joined_) {
            if (c.find(needle) != std::string::npos) {
                ++n;
            }
        }
        return n;
    }

    std::vector<std::vector<std::string>> calls;
    // gh since 2.97.0 prints no raw body with escape sequences unless it is told to; an older gh
    // does not know the flag.
    bool guards_escapes = true;

    // A call whose argv contains `needle` is answered only after `delay` on the caller's executor,
    // so a test can hold one request open while another call runs.
    void hold(std::string needle, std::chrono::milliseconds delay) {
        holds_.emplace_back(std::move(needle), delay);
    }

    boost::asio::awaitable<std::expected<Output, std::string>>
    run(std::vector<std::string> args,
        std::string_view /*stdin_data*/,
        const std::filesystem::path& /*cwd*/) override {
        std::string joined;
        for (const auto& a : args) {
            joined += joined.empty() ? "" : " ";
            joined += a;
        }
        calls.push_back(args);
        joined_.push_back(joined);
        for (const auto& [needle, delay] : holds_) {
            if (joined.find(needle) != std::string::npos) {
                boost::asio::steady_timer t(co_await boost::asio::this_coro::executor, delay);
                co_await t.async_wait(boost::asio::use_awaitable);
            }
        }
        for (auto& r : rules_) {
            bool all = true;
            for (const auto& n : r.needles) {
                all = all && joined.find(n) != std::string::npos;
            }
            if (!all) {
                continue;
            }
            auto out = r.outputs.front();
            constexpr std::string_view kFlag = "--allow-escape-sequences";
            const bool flagged = std::ranges::contains(args, kFlag);
            if (flagged && !guards_escapes) {
                co_return Output{
                    .exit_code = 1,
                    .out = {},
                    .err = config::Said(std::format("unknown flag: {}\n\nUsage:  gh api <endpoint> "
                                                    "[flags]\n\nFlags:\n{}",
                                                    kFlag,
                                                    std::string(2000, '-')),
                                        8192,
                                        known())};
            }
            if (guards_escapes && !flagged && args.front() == "api" && out.exit_code == 0 &&
                joined.ends_with("/logs") &&
                (out.out.contains('\x1b') || out.out.contains("\xc2\x9b"))) {
                co_return Output{.exit_code = 1,
                                 .out = {},
                                 .err = "the response contains terminal escape sequences; pass "
                                        "--allow-escape-sequences to output it anyway\n"};
            }
            if (r.outputs.size() > 1) {
                r.outputs.pop_front();
            }
            co_return out;
        }
        co_return Output{
            .exit_code = 1,
            .out = {},
            .err = config::Said("fake gh: no rule for: " + joined.substr(0, 120), 200, nullptr)};
    }

private:
    struct Rule {
        std::vector<std::string> needles;
        std::deque<Output> outputs;
    };

    std::vector<Rule> rules_;
    std::vector<std::string> joined_;
    std::vector<std::pair<std::string, std::chrono::milliseconds>> holds_;
};

} // namespace lol::test
