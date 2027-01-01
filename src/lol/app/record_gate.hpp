#pragma once

#include "lol/agent/ports.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace lol::app {

// A run's tools, behind the record of what the checkout looked like before the run touched it
// (contracts § 4): the first call that can write takes it, so the model's first words wait for no
// git, and what the user saves while the model thinks is still the user's. Calls that only look
// pass at once.
class RecordGate final : public agent::Toolbox {
public:
    // `record` runs to its end at most once. When it throws (Esc), the next caller tries again.
    RecordGate(agent::Toolbox& base,
               const boost::asio::any_io_executor& executor,
               std::function<boost::asio::awaitable<void>()> record);

    // Returns once the record is complete; one caller takes it, the others wait for that one.
    boost::asio::awaitable<void> ensure();

    [[nodiscard]] bool recorded() const { return recorded_; }

    [[nodiscard]] std::vector<provider::ToolDef> defs() const override { return base_.defs(); }

    [[nodiscard]] bool parallel_safe(const provider::ToolCall& call) const override {
        return base_.parallel_safe(call);
    }

    [[nodiscard]] bool own_bound(const provider::ToolCall& call) const override {
        return base_.own_bound(call);
    }

    boost::asio::awaitable<agent::CallOutcome> call(const provider::ToolCall& call,
                                                    const agent::CallContext& ctx) override;

    void begin_turn(std::string_view agent) override { base_.begin_turn(agent); }

    // What changed on disk reaches the model through the base's step, behind the gate as before.
    boost::asio::awaitable<void> begin_step(std::string_view agent) override {
        co_await base_.begin_step(agent);
    }

    void forget_reads(std::string_view agent,
                      std::span<const std::filesystem::path> paths) override {
        base_.forget_reads(agent, paths);
    }

    void forget_shown(std::string_view agent, std::span<const std::string> calls) override {
        base_.forget_shown(agent, calls);
    }

    boost::asio::awaitable<std::string>
    files_now(std::string_view agent, std::filesystem::path start, std::string since) override {
        co_return co_await base_.files_now(agent, std::move(start), std::move(since));
    }

    [[nodiscard]] std::filesystem::path cwd(std::string_view agent,
                                            const std::filesystem::path& start) override {
        return base_.cwd(agent, start);
    }

    [[nodiscard]] std::shared_ptr<tools::Reminders> reminders(std::string_view agent) override {
        return base_.reminders(agent);
    }

private:
    using Token = boost::asio::experimental::concurrent_channel<void(boost::system::error_code)>;

    agent::Toolbox& base_;
    std::function<boost::asio::awaitable<void>()> record_;
    Token token_; // holds one message: who has it, records
    std::atomic<bool> recorded_{false};
};

// Can this tool change nothing in the checkout, whatever its arguments? A name not known here can.
[[nodiscard]] bool only_looks(std::string_view tool);

} // namespace lol::app
