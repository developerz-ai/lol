// ci_logs (contracts § 3b): the error lines of every failed job, then its tail; full logs on disk.

#include "lol/tools/forge/ci_logs.hpp"

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/services.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::tools::forge {

namespace asio = boost::asio;

namespace {

constexpr std::size_t kMaxErrorLines = 300;

std::string_view strip_stamp(std::string_view line) {
    // "2026-12-14T10:00:00.1234567Z message"
    if (line.size() > 20 && line[4] == '-' && line[7] == '-' && line[10] == 'T') {
        const auto sp = line.find(' ');
        if (sp != std::string_view::npos && sp > 18 && line[sp - 1] == 'Z') {
            return line.substr(sp + 1);
        }
    }
    return line;
}

bool interesting(std::string_view line) {
    static constexpr std::array<std::string_view, 4> kWords{"error", "failed", "panic", "assert"};
    if (line.find("✗") != std::string_view::npos) {
        return true;
    }
    std::string l(line);
    std::ranges::transform(
        l, l.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return std::ranges::any_of(kWords,
                               [&l](std::string_view w) { return l.find(w) != std::string::npos; });
}

std::string safe_name(std::string_view s) {
    std::string out;
    for (const char c : s) {
        out.push_back(
            std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_' ? c : '_');
    }
    return out.substr(0, 60);
}

struct FailedJob {
    std::int64_t run_id = 0;
    std::int64_t id = 0;
    std::string name;
};

constexpr int kMaxJobPages = 20; // 2000 jobs in one run

bool failed_conclusion(std::string_view c) {
    return c == "failure" || c == "timed_out" || c == "cancelled" || c == "startup_failure" ||
           c == "FAILURE" || c == "TIMED_OUT" || c == "CANCELLED" || c == "STARTUP_FAILURE";
}

bool name_matches(std::string_view name, std::string_view filter) {
    if (filter.empty()) {
        return true;
    }
    auto lower = [](std::string_view s) {
        std::string o(s);
        std::ranges::transform(
            o, o.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return o;
    };
    return lower(name).find(lower(filter)) != std::string::npos;
}

asio::awaitable<std::expected<std::vector<FailedJob>, std::string>> jobs_of_run(
    GhRunner& gh, std::int64_t run, std::string_view filter, const std::filesystem::path& cwd) {
    // Every page: a run's only failed job can sit past the first 100.
    std::vector<FailedJob> out;
    std::int64_t seen = 0;
    for (int page = 1;; ++page) {
        if (page > kMaxJobPages) {
            co_return std::unexpected(
                std::format("run {}: more than {} pages of jobs; stopped", run, kMaxJobPages));
        }
        // Named argv: GCC 14 ICEs on a braced list with temporaries inside co_await.
        std::vector<std::string> argv{
            "api",
            std::format(
                "repos/{{owner}}/{{repo}}/actions/runs/{}/jobs?filter=latest&per_page=100&page={}",
                run,
                page)};
        auto v = co_await run_json(gh, std::move(argv), cwd);
        if (!v) {
            co_return std::unexpected(v.error());
        }
        const auto* jobs = at(*v, {"jobs"});
        if (jobs == nullptr || !jobs->is_array()) {
            co_return std::unexpected(
                std::format("run {}: the jobs response has no jobs list", run));
        }
        for (const auto& j : jobs->as_array()) {
            const auto name = str_at(j, {"name"});
            const bool wanted = filter.empty() ? failed_conclusion(str_at(j, {"conclusion"}))
                                               : name_matches(name, filter);
            const auto* id = at(j, {"id"});
            if (wanted && id != nullptr && id->is_int64()) {
                out.push_back(FailedJob{.run_id = run, .id = id->as_int64(), .name = name});
            }
        }
        seen += static_cast<std::int64_t>(jobs->as_array().size());
        const auto* total = at(*v, {"total_count"});
        if (jobs->as_array().empty() || total == nullptr || !total->is_int64() ||
            seen >= total->as_int64()) {
            break;
        }
    }
    co_return out;
}

asio::awaitable<ToolResult> run_ci_logs(const Args& args, Ctx& ctx) {
    auto* gh = ctx.services.gh;
    if (gh == nullptr) {
        co_return no_gh();
    }
    const auto filter = opt_str(args, "job");
    std::vector<FailedJob> jobs;
    std::string header;
    if (const auto run = opt_int(args, "run")) {
        auto got = co_await jobs_of_run(*gh, *run, filter, ctx.cwd);
        if (!got) {
            co_return fail(got.error());
        }
        jobs = std::move(*got);
        header = std::format("run {}", *run);
    } else {
        auto s = co_await fetch_status(*gh, opt_int(args, "pr"), ctx.cwd);
        if (!s) {
            co_return fail(s.error());
        }
        header =
            std::format("PR #{} · verdict {}", s->facts.number, to_string(s->decision.verdict));
        for (const auto& c : s->facts.checks) {
            const bool wanted =
                filter.empty() ? c.state == CheckState::failure : name_matches(c.name, filter);
            if (wanted && c.job_id != 0) {
                jobs.push_back(FailedJob{.run_id = c.run_id, .id = c.job_id, .name = c.name});
            }
        }
    }
    if (jobs.empty()) {
        co_return ok(std::format(
            "{}: no {} jobs with logs", header, filter.empty() ? "failed" : "matching"));
    }
    std::string out = header;
    const auto dir = ctx.scratch_dir / "ci";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    for (const auto& job : jobs) {
        auto log = co_await run_text(
            *gh,
            {"api", std::format("repos/{{owner}}/{{repo}}/actions/jobs/{}/logs", job.id)},
            ctx.cwd);
        out += std::format("\n\n== {} (run {}, job {})\n", job.name, job.run_id, job.id);
        if (!log) {
            out += "log unavailable: " + log.error();
            continue;
        }
        out += digest_log(*log);
        // The job id keeps names that sanitize alike (`lint (a)`, `lint [a]`) apart.
        const auto path =
            dir / std::format("{}-{}-{}.log", job.run_id, job.id, safe_name(job.name));
        if (ec) {
            out += std::format("\nfull log not saved: {}: {}", dir.string(), ec.message());
        } else if (auto w = write_atomic(path, *log); !w) {
            out += "\nfull log not saved: " + w.error();
        } else {
            out += "\nfull log: " + path.string();
        }
    }
    co_return ok(std::move(out));
}

} // namespace

std::string digest_log(std::string_view log, std::size_t context, std::size_t tail) {
    std::vector<std::string_view> lines;
    while (!log.empty()) {
        const auto nl = log.find('\n');
        auto line = log.substr(0, nl);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        lines.push_back(strip_stamp(line));
        log = nl == std::string_view::npos ? std::string_view{} : log.substr(nl + 1);
    }
    // Windows that reach into the tail are printed there, once, not twice.
    const auto from = lines.size() > tail ? lines.size() - tail : 0;
    std::vector<bool> keep(lines.size(), false);
    bool matched = false;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (interesting(lines[i])) {
            matched = true;
            const auto lo = i > context ? i - context : 0;
            const auto hi = std::min(lines.size() - 1, i + context);
            for (auto k = lo; k <= hi; ++k) {
                keep[k] = true;
            }
        }
    }
    std::string out = "error lines:\n";
    std::size_t shown = 0;
    bool any = false;
    for (std::size_t i = 0; i < from; ++i) {
        if (!keep[i]) {
            continue;
        }
        if (shown == kMaxErrorLines) {
            out += "… more error lines in the full log\n";
            break;
        }
        if (any && !keep[i - 1]) {
            out += "…\n";
        }
        out += lines[i];
        out += '\n';
        any = true;
        ++shown;
    }
    if (!matched) {
        out += "(none matched error|failed|panic|assert|✗)\n";
    } else if (!any) {
        out += "(all in the last lines below)\n";
    }
    out += std::format("last {} lines:\n", lines.size() - from);
    for (auto i = from; i < lines.size(); ++i) {
        out += lines[i];
        out += '\n';
    }
    if (!out.empty() && out.back() == '\n') {
        out.pop_back();
    }
    return out;
}

constexpr std::string_view kSchema = R"json({
    "type": "object",
    "properties": {
        "pr": {
            "type": "integer",
            "description": "PR number (default: the current branch's PR)"
        },
        "run": {
            "type": "integer",
            "description": "a workflow run id instead of a PR"
        },
        "job": {
            "type": "string",
            "description": "only jobs whose name contains this"
        }
    }
})json";

Tool ci_logs_tool() {
    return Tool{
        .name = "ci_logs",
        .description =
            "Why CI failed, in one call: for each failed job (of the PR's head, default the "
            "current "
            "branch's PR, or of a run) the error lines with 5 lines of context, then the last 100 "
            "lines; the full log is saved under tmp/lol/ci/ with its path. job narrows by name.",
        .schema = schema(kSchema),
        .run = run_ci_logs,
    };
}

} // namespace lol::tools::forge
