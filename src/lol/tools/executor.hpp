#pragma once

// The seam every tool call goes through (17-client-server.md): the agent never calls a Tool
// directly. v1 ships only LocalExecutor; a remote executor would speak JSON-RPC over ssh.

#include "lol/tools/result.hpp"
#include "lol/tools/tool.hpp"

#include <boost/asio/awaitable.hpp>
#include <boost/json/value.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace lol::config {
class Scrubber;
} // namespace lol::config

namespace lol::tools {

inline constexpr std::size_t kResultCapBytes = 50UZ * 1024; // one result, to the model
inline constexpr std::size_t kStepCapBytes = 60UZ * 1024;   // all results of one model step
inline constexpr std::size_t kStepCapMaxBytes = 1024UZ * 1024;

// What one model step may show of tool output, for a window of `window_tokens` (0 = unknown): a
// tenth of the window (~4 bytes a token), never below the 60 KB a small window gets nor above
// 1 MiB. A 1M-token model pages a big file in a few steps instead of dozens, and a small one keeps
// room for its history.
[[nodiscard]] constexpr std::size_t step_cap_bytes(std::size_t window_tokens) noexcept {
    const auto share = window_tokens / 10 * 4;
    return std::clamp(share, kStepCapBytes, kStepCapMaxBytes);
}

// One result's share of the step: five sixths (50 of 60 KB), at every window.
[[nodiscard]] constexpr std::size_t result_cap_bytes(std::size_t window_tokens) noexcept {
    return step_cap_bytes(window_tokens) / 6 * 5;
}

static_assert(result_cap_bytes(0) == kResultCapBytes);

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

// What a call brought and the model is not shown whole, in a file of its own below the scratch dir
// (create_private_unique): `out/main-call_7-1.txt`. Returns the path that the result then names.
[[nodiscard]] std::expected<std::filesystem::path, std::string>
save_result(const Ctx& ctx,
            const std::filesystem::path& rel_dir,
            std::string_view content,
            std::string_view extension = ".txt");

// A result past `limit`: its first lines (up to kKeepHead) and last ones (up to kKeepTail), with
// note(first left-out line, bytes left out) between them, the whole at most `limit` bytes and cut
// between characters and through no secret (config::first_bytes). A command's exit line and a test
// run's verdict both stay in sight; whoever shrinks a result (this executor, the loop's step
// budget) shrinks it this way.
inline constexpr std::size_t kKeepHead = 2UZ * 1024;
inline constexpr std::size_t kKeepTail = 8UZ * 1024;
[[nodiscard]] std::string
keep_ends(std::string_view text,
          std::size_t limit,
          const std::function<std::string(std::size_t, std::size_t)>& note,
          const config::Scrubber* known = nullptr);

// The exact call that pages `file` from `from_line` on (1-based): every note that cuts output names
// it, so the model's next step is one copy away.
[[nodiscard]] std::string page_call(const std::filesystem::path& file, std::size_t from_line);

// A call as it ran: its result, and the tool that ran it once its name was repaired (`Edit`,
// `str_replace` → `edit`); the name as called when no tool took it.
struct Dispatched {
    ToolResult result;
    std::string tool;
};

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
    [[nodiscard]] virtual boost::asio::awaitable<Dispatched>
    dispatch(std::string_view name, const boost::json::value& args, Ctx& ctx) = 0;

    // dispatch() for a caller that needs only the result.
    [[nodiscard]] boost::asio::awaitable<ToolResult>
    call(std::string_view name, const boost::json::value& args, Ctx& ctx);
};

class LocalExecutor final : public Executor {
public:
    explicit LocalExecutor(const Registry& registry) noexcept : registry_(registry) {}

    [[nodiscard]] boost::asio::awaitable<Dispatched>
    dispatch(std::string_view name, const boost::json::value& args, Ctx& ctx) override;

private:
    const Registry& registry_;
};

} // namespace lol::tools
