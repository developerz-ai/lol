#pragma once

// The seam every tool call goes through (17-client-server.md): the agent never calls a Tool
// directly. v1 ships only LocalExecutor; a remote executor would speak JSON-RPC over ssh.

#include "lol/tools/result.hpp"
#include "lol/tools/tool.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/value.hpp>

#include <atomic>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

namespace lol::tools {

inline constexpr std::size_t kResultCapBytes = 50UZ * 1024; // one result, to the model
inline constexpr std::size_t kStepCapBytes = 60UZ * 1024;   // all results of one model step

// The per-step output budget (contracts § 3): parallel calls of one step share it; the first
// results are shown verbatim, later ones past the cap are spilled whole to a file.
class StepBudget {
public:
    explicit StepBudget(std::size_t cap = kStepCapBytes) noexcept : left_(cap) {}

    // Reserves n bytes; false (nothing reserved) when they do not fit.
    [[nodiscard]] bool take(std::size_t n) noexcept;
    // Reserves min(n, what is left) in one step and returns it: two parallel calls can never
    // both be granted the same remaining bytes.
    [[nodiscard]] std::size_t take_up_to(std::size_t n) noexcept;

    [[nodiscard]] std::size_t left() const noexcept { return left_.load(); }

private:
    std::atomic<std::size_t> left_;
};

// Writes text to <dir>/<safe_stem(id)>.txt and returns the path (the "[left out: … saved to …]"
// pointer).
[[nodiscard]] std::expected<std::filesystem::path, std::string>
spill_text(const std::filesystem::path& dir, std::string_view id, std::string_view text);

class Executor {
public:
    Executor() = default;
    Executor(const Executor&) = delete;
    Executor& operator=(const Executor&) = delete;
    Executor(Executor&&) = delete;
    Executor& operator=(Executor&&) = delete;
    virtual ~Executor() = default;

    // Repairs and validates the call, runs it, bounds its output and appends pending reminders.
    // Never throws: every failure is an is_error result naming the cause.
    [[nodiscard]] virtual boost::asio::awaitable<ToolResult>
    call(std::string_view name, const boost::json::value& args, Ctx& ctx) = 0;
};

class LocalExecutor final : public Executor {
public:
    explicit LocalExecutor(const Registry& registry) noexcept : registry_(registry) {}

    [[nodiscard]] boost::asio::awaitable<ToolResult>
    call(std::string_view name, const boost::json::value& args, Ctx& ctx) override;

private:
    const Registry& registry_;
};

} // namespace lol::tools
