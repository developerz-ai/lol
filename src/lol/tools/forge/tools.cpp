// `pr` and `pr_write` (contracts § 3b): the PR loop as two tools split by effect, each one flat
// object with an `action` enum. The detail an agent needs when a call is wrong lives in the error
// text, not in the schema: every byte of a description is paid on every step (§ 3c).

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/walk.hpp"

#include <array>
#include <expected>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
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
        "path": {
            "type": "string"
        },
        "offset": {
            "type": "integer"
        },
        "limit": {
            "type": "integer"
        },
        "run": {
            "type": "integer",
            "description": "logs: a workflow run instead of the PR"
        },
        "job": {
            "type": "string",
            "description": "logs: jobs whose name contains this"
        },
        "dir": {
            "type": "string",
            "description": "another repository's checkout, for its PRs"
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
            "description": "default: the current branch's PR"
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
                        "type": "string",
                        "description": "omit: resolve only"
                    },
                    "resolve": {
                        "type": "boolean",
                        "description": "default true"
                    }
                },
                "required": ["thread_id"]
            }
        },
        "method": {
            "type": "string",
            "enum": ["squash", "merge", "rebase"],
            "description": "default squash"
        },
        "dir": {
            "type": "string",
            "description": "another repository's checkout, for its PRs"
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

// The call as one in the checkout that `dir` names: gh and git take the repository from where they
// run. The top of it, no directory in it: in one that a clone never filled, within the project,
// they would take the project.
std::expected<Ctx, std::string> in_checkout(const Args& args, const Ctx& ctx) {
    auto there = ctx;
    if (const auto dir = opt_str(args, "dir"); !dir.empty()) {
        there.cwd = ctx.resolve(dir);
        there.repo_root = there.cwd;
        std::error_code ec;
        if (!std::filesystem::is_directory(there.cwd, ec) || search::git_dir(there.cwd).empty()) {
            return std::unexpected(std::format(
                "`dir`: {} is no git checkout. Name the top directory of one of the PR's "
                "repository; with none here, clone it first: `git clone <url> {}/<name>`",
                there.cwd.string(),
                ctx.scratch_dir.string()));
        }
    } else if (!of_project(ctx) && search::enclosing_repo(ctx.cwd).empty()) {
        return std::unexpected(std::format("{} is in no git repository: name the checkout of the "
                                           "PR's repository with `dir`",
                                           ctx.cwd.string()));
    }
    return there;
}

asio::awaitable<ToolResult> read_pr(std::string_view action, const Args& args, Ctx& ctx) {
    if (action == "threads") {
        co_return co_await pr_threads_action(args, ctx);
    }
    if (action == "logs") {
        co_return co_await pr_logs_action(args, ctx);
    }
    if (action == "wait") {
        co_return co_await pr_wait_action(args, ctx);
    }
    co_return co_await pr_status_action(args, ctx);
}

asio::awaitable<ToolResult> write_pr(std::string_view action, const Args& args, Ctx& ctx) {
    if (action == "create") {
        co_return co_await pr_create_action(args, ctx);
    }
    if (action == "reply") {
        co_return co_await pr_reply_action(args, ctx);
    }
    co_return co_await pr_merge_action(args, ctx);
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
    auto there = in_checkout(args, ctx);
    if (!there) {
        co_return fail(there.error());
    }
    auto result = co_await read_pr(*action, args, *there);
    result.content += where_it_is(*there);
    co_return result;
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
    auto there = in_checkout(args, ctx);
    if (!there) {
        co_return fail(there.error());
    }
    auto result = co_await write_pr(*action, args, *there);
    result.content += where_it_is(*there);
    co_return result;
}

} // namespace

bool of_project(const Ctx& ctx) {
    return !ctx.services.in_project || ctx.services.in_project(ctx.cwd);
}

std::string where_it_is(const Ctx& ctx) {
    return of_project(ctx) ? std::string()
                           : std::format("\nThis is about a PR of another repository: each further "
                                         "call about it takes dir: \"{}\"",
                                         ctx.cwd.string());
}

Tool pr_tool() {
    return Tool{
        .name = "pr",
        .description = "Read a GitHub PR, instead of gh in bash. `{}`: this branch's PR "
                       "status (is CI green, can it merge, open threads). threads: what reviewers "
                       "said. logs: why CI failed. wait: until checks finish (never poll).",
        .schema = schema(kPrSchema),
        .run = run_pr,
    };
}

Tool pr_write_tool() {
    return Tool{
        .name = "pr_write",
        .description =
            "Change a GitHub PR, instead of gh in bash: create it, reply to and resolve review "
            "threads, or merge it once its fresh status is green.",
        .schema = schema(kPrWriteSchema),
        .run = run_pr_write,
    };
}

} // namespace lol::tools::forge
