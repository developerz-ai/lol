// `pr` and `pr_write` (contracts § 3b): the PR loop as two tools split by effect, each one flat
// object with an `action` enum. The detail an agent needs when a call is wrong lives in the error
// text, not in the schema: every byte of a description is paid on every step (§ 3c).

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/services.hpp"

#include <array>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace lol::tools::forge {

namespace asio = boost::asio;

namespace {

constexpr std::array<Action, 4> kReadActions{
    Action{.name = "status", .read_only = true},
    Action{.name = "threads", .read_only = true},
    Action{.name = "logs", .read_only = true},
    Action{.name = "wait", .read_only = true},
};

constexpr std::array<Action, 3> kWriteActions{
    Action{.name = "create", .read_only = false},
    Action{.name = "reply", .read_only = false},
    Action{.name = "merge", .read_only = false},
};

constexpr std::string_view kPrSchema = R"json({
    "type": "object",
    "properties": {
        "action": {
            "type": "string",
            "enum": ["status", "threads", "logs", "wait"],
            "description": "default status"
        },
        "pr": {
            "type": "integer",
            "description": "default: the current branch's PR"
        },
        "all": {
            "type": "boolean",
            "description": "threads: include resolved"
        },
        "run": {
            "type": "integer",
            "description": "logs: a workflow run instead of the PR"
        },
        "job": {
            "type": "string",
            "description": "logs: jobs whose name contains this"
        }
    }
})json";

constexpr std::string_view kPrWriteSchema = R"json({
    "type": "object",
    "properties": {
        "action": {
            "type": "string",
            "enum": ["create", "reply", "merge"]
        },
        "pr": {
            "type": "integer",
            "description": "merge: default the current branch's PR"
        },
        "title": {
            "type": "string"
        },
        "body": {
            "type": "string",
            "description": "create: markdown"
        },
        "base": {
            "type": "string"
        },
        "draft": {
            "type": "boolean"
        },
        "replies": {
            "type": "array",
            "items": {
                "type": "object",
                "properties": {
                    "thread_id": {
                        "type": "string"
                    },
                    "body": {
                        "type": "string"
                    },
                    "resolve": {
                        "type": "boolean",
                        "description": "default true"
                    }
                },
                "required": ["thread_id", "body"]
            }
        },
        "method": {
            "type": "string",
            "enum": ["squash", "merge", "rebase"],
            "description": "default squash"
        },
        "admin": {
            "type": "boolean",
            "description": "merge without a missing bot review: only when the user asked to"
        },
        "waiver": {
            "type": "string",
            "description": "admin: the status's waiver line the user agreed to"
        }
    },
    "required": ["action"]
})json";

// The arguments an action cannot run without; the error names exactly the missing one.
std::string missing_argument(std::string_view action, const Args& args) {
    struct Need {
        std::string_view action;
        std::string_view arg;
    };

    constexpr std::array<Need, 3> kNeeds{
        Need{.action = "create", .arg = "title"},
        Need{.action = "create", .arg = "body"},
        Need{.action = "reply", .arg = "replies"},
    };
    for (const auto& n : kNeeds) {
        if (n.action == action && !args.contains(n.arg)) {
            return std::format("pr_write {} needs `{}`", action, n.arg);
        }
    }
    return {};
}

asio::awaitable<ToolResult> run_pr(const Args& args, Ctx& ctx) {
    const auto allowed = allowed_actions(kReadActions, Tier::main);
    auto action = resolve_action(args, "pr", kReadActions, allowed, "status");
    if (!action) {
        co_return fail(action.error());
    }
    if (ctx.services.gh == nullptr) {
        co_return no_gh();
    }
    if (*action == "threads") {
        co_return co_await pr_threads_action(args, ctx);
    }
    if (*action == "logs") {
        co_return co_await pr_logs_action(args, ctx);
    }
    if (*action == "wait") {
        co_return co_await pr_wait_action(args, ctx);
    }
    co_return co_await pr_status_action(args, ctx);
}

asio::awaitable<ToolResult> run_pr_write(const Args& args, Ctx& ctx) {
    const auto allowed = allowed_actions(kWriteActions, Tier::main);
    auto action = resolve_action(args, "pr_write", kWriteActions, allowed, "");
    if (!action) {
        co_return fail(action.error());
    }
    if (auto missing = missing_argument(*action, args); !missing.empty()) {
        co_return fail(std::move(missing));
    }
    if (ctx.services.gh == nullptr) {
        co_return no_gh();
    }
    if (*action == "create") {
        co_return co_await pr_create_action(args, ctx);
    }
    if (*action == "reply") {
        co_return co_await pr_reply_action(args, ctx);
    }
    co_return co_await pr_merge_action(args, ctx);
}

} // namespace

Tool pr_tool() {
    return Tool{
        .name = "pr",
        .description = "Read a GitHub PR, instead of gh in bash. `pr {}`: this branch's PR "
                       "status (is CI green, can it merge, open threads). threads: what reviewers "
                       "said. logs: why CI failed. wait: until checks finish (never poll).",
        .schema = schema(kPrSchema),
        .run = run_pr,
    };
}

Tool pr_write_tool() {
    return Tool{
        .name = "pr_write",
        .description = "Change a GitHub PR, instead of gh in bash (bash refuses gh writes): "
                       "create it, reply to (and resolve) review threads, or merge it once its "
                       "fresh status is green.",
        .schema = schema(kPrWriteSchema),
        .run = run_pr_write,
    };
}

} // namespace lol::tools::forge
