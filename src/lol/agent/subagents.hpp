#pragma once

#include "lol/agent/imports.hpp"
#include "lol/agent/loop.hpp"
#include "lol/agent/mailbox.hpp"
#include "lol/agent/ownership.hpp"
#include "lol/agent/staff.hpp"
#include "lol/agent/toolset.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// The `task` tool: many agents, one checkout, the file set is the lock (docs/idea/05).
namespace lol::agent {

inline constexpr std::size_t kDefaultWidth = 6;
// A worker on a cheap pick that is sent back this often has failed its check as often: the
// planner's model goes on from its findings, instead of more cheap attempts.
inline constexpr int kFailedChecks = 2;

struct HiveSetup {
    std::size_t width = kDefaultWidth;
    std::string system;         // the main system prompt: one cached prefix for every agent
    std::string brief_template; // prompts/subagent.md
    std::string plan_brief;     // prompts/plan.md, in front of a planner's task
    int max_tokens = 32000;
    std::int64_t window = 128'000;
    CompactPolicy compact;
    std::optional<imports::InstructionSet> instructions;
};

// Everything a hive borrows; owned by the app (or a test) and outliving the hive.
struct HiveDeps {
    Model& model;
    Toolbox& tools; // the base tools (slice 06), shared by every member
    Observer& observer;
    Shell& shell;
    PostOffice& post;
    Ownership& ownership;
    StaffBoard& staff;
    const ModelResolver& resolver;
    const imports::RoleCatalog& roles;
    std::filesystem::path cwd;
    std::filesystem::path scratch_dir;
    CommandLog* commands = nullptr;
    Compactor* compactor = nullptr;
    // The read-only tier (contracts § 3c), for explore and review; null = `tools` less the edits.
    Toolbox* read_only_tools = nullptr;
};

class Hive : public std::enable_shared_from_this<Hive> {
public:
    [[nodiscard]] static std::shared_ptr<Hive>
    create(boost::asio::any_io_executor executor, HiveDeps deps, HiveSetup setup);

    Hive(const Hive&) = delete;
    Hive& operator=(const Hive&) = delete;
    Hive(Hive&&) = delete;
    Hive& operator=(Hive&&) = delete;
    ~Hive() = default;

    // For the coordinator only: subagents never get `task` (depth 1).
    [[nodiscard]] LocalTool task_tool();
    // `send {to, text}` for the participant named `sender`.
    [[nodiscard]] LocalTool send_tool(std::string sender);

    // Members spawned from here on use these; `compactor` must outlive the hive.
    void use(Compactor& compactor, std::string system);
    void use(CompactPolicy policy);

    // Esc on main: every member stops its model stream and tools.
    void cancel_all();
    // Cancels everything still running and waits for background members to finish.
    [[nodiscard]] boost::asio::awaitable<void> shutdown();

    [[nodiscard]] std::size_t running() const;

private:
    struct Member;
    using Gate = boost::asio::experimental::concurrent_channel<void(boost::system::error_code)>;
    using Done = boost::asio::experimental::concurrent_channel<void(boost::system::error_code)>;

    Hive(boost::asio::any_io_executor executor, HiveDeps deps, HiveSetup setup);

    boost::asio::awaitable<CallOutcome> task(const provider::ToolCall& call,
                                             const CallContext& ctx);
    // `self` keeps the hive alive for the whole call: the tools only hold it weakly.
    static boost::asio::awaitable<CallOutcome> task_holding(std::shared_ptr<Hive> self,
                                                            const provider::ToolCall& call,
                                                            const CallContext& ctx);
    static boost::asio::awaitable<void> run_background(std::shared_ptr<Hive> self,
                                                       std::shared_ptr<Member> member,
                                                       std::string brief,
                                                       std::string parent,
                                                       std::shared_ptr<void> held);
    boost::asio::awaitable<std::expected<std::shared_ptr<Member>, std::string>>
    spawn(const boost::json::object& args);

    // The report, and whether the agent completed its turn (a refusal to start, a failure or a
    // cancellation is a tool error to the caller).
    struct Report {
        std::string text;
        bool ok = false;
    };

    // The planner's model takes over a worker that lol picked; the caller holds mu_.
    void escalate(Member& member);

    boost::asio::awaitable<Report> run_member(std::shared_ptr<Member> member, std::string brief);

    // The checkout as the post-run audit sees it: its root, HEAD, and every dirty or untracked
    // path (root-relative, git status -z) → content hash (0 = gone).
    struct TreeState {
        std::filesystem::path top;
        std::string head;
        std::map<std::string, std::uint64_t, std::less<>> files;
    };

    boost::asio::awaitable<TreeState> tree_state();
    // Paths committed between two HEADs (git diff --name-only -z).
    boost::asio::awaitable<std::vector<std::string>> committed_between(const TreeState& before,
                                                                       const TreeState& after);
    // A name no member holds; the caller holds mu_ and inserts the member under the same lock.
    std::string unique_name_locked(std::string_view role, const std::vector<std::string>& files);

    boost::asio::any_io_executor executor_;
    HiveDeps deps_;
    HiveSetup setup_;
    Gate gate_;
    Done done_;
    mutable std::mutex mu_;
    std::map<std::string, std::shared_ptr<Member>, std::less<>> members_;
    std::size_t background_started_ = 0;
    bool closing_ = false; // shutdown began: no new background work runs uncancelled
    std::size_t running_ = 0;
};

} // namespace lol::agent
