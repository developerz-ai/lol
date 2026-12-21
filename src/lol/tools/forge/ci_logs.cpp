// pr logs (contracts § 3b): the error lines of every failed job, then its tail; full logs on disk.

#include "lol/tools/forge/ci_logs.hpp"

#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/services.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <deque>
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
    // Words that only look like a failure: a zero count in a summary, an expected failure, a
    // compiler flag. Blanked before the words are looked for.
    static constexpr std::array<std::string_view, 13> kQuiet{" 0 failed",
                                                             " 0 errors",
                                                             " 0 error",
                                                             "failed: 0",
                                                             "failures: 0",
                                                             "errors: 0",
                                                             "failed=0",
                                                             "errors=0",
                                                             "xfailed",
                                                             "xfail",
                                                             "expected failure",
                                                             "-werror",
                                                             "error_reporting"};
    if (line.find("✗") != std::string_view::npos) {
        return true;
    }
    std::string l = " ";
    l += line;
    std::ranges::transform(
        l, l.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const auto q : kQuiet) {
        for (auto at = l.find(q); at != std::string::npos; at = l.find(q, at)) {
            l.replace(at, q.size(), q.size(), ' ');
        }
    }
    return std::ranges::any_of(kWords,
                               [&l](std::string_view w) { return l.find(w) != std::string::npos; });
}

// Names a place in a file: `src/a.cpp:12`, `(tests/b.py:40)`.
bool names_place(std::string_view line) {
    for (auto c = line.find(':'); c != std::string_view::npos; c = line.find(':', c + 1)) {
        if (c + 1 == line.size() || std::isdigit(static_cast<unsigned char>(line[c + 1])) == 0) {
            continue;
        }
        const auto start = line.find_last_of(" \t(\"'", c);
        const auto path = line.substr(start == std::string_view::npos ? 0 : start + 1,
                                      c - (start == std::string_view::npos ? 0 : start + 1));
        const auto dot = path.rfind('.');
        if (dot != std::string_view::npos && dot > 0 && dot + 1 < path.size()) {
            return true;
        }
    }
    return false;
}

// How surely an error line is the error: GitHub's annotation, then a compiler's or test
// runner's file:line, then any line with an error word.
int rank(std::string_view line) {
    if (line.contains("##[error]")) {
        return 2;
    }
    return names_place(line) ? 1 : 0;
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
    bool matched = false;
    std::vector<std::size_t> hits; // error lines above the tail
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (interesting(lines[i])) {
            matched = true;
            if (i < from) {
                hits.push_back(i);
            }
        }
    }
    // More than fit: GitHub's ##[error] lines first, then lines that name a file:line, then the
    // rest; within each, the last first (a build ends on its real error, noise comes before).
    std::ranges::stable_sort(hits, [&lines](std::size_t a, std::size_t b) {
        const auto ra = rank(lines[a]);
        const auto rb = rank(lines[b]);
        return ra != rb ? ra > rb : a > b;
    });
    std::vector<bool> keep(from, false);
    std::size_t kept = 0;
    std::size_t dropped = 0;
    for (const auto i : hits) {
        const auto lo = i > context ? i - context : 0;
        const auto hi = std::min(from - 1, i + context);
        std::size_t fresh = 0;
        for (auto k = lo; k <= hi; ++k) {
            fresh += keep[k] ? 0U : 1U;
        }
        if (kept + fresh > kMaxErrorLines) {
            ++dropped;
            continue;
        }
        for (auto k = lo; k <= hi; ++k) {
            keep[k] = true;
        }
        kept += fresh;
    }
    std::string out = "error lines:\n";
    bool any = false;
    for (std::size_t i = 0; i < from; ++i) {
        if (!keep[i]) {
            continue;
        }
        if (any && !keep[i - 1]) {
            out += "…\n";
        }
        out += lines[i];
        out += '\n';
        any = true;
    }
    if (dropped > 0) {
        out += std::format("… {} more error lines not shown: the full log has them\n", dropped);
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

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool word_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

// `name` in `line` as a whole word: `parse` is not in `parser`, and is in `parse_test`.
bool names(std::string_view line, std::string_view name) {
    for (auto at = line.find(name); at != std::string_view::npos; at = line.find(name, at + 1)) {
        const auto after = at + name.size();
        const bool starts = at == 0 || !word_char(line[at - 1]) || line[at - 1] == '_';
        const bool ends = after == line.size() || !word_char(line[after]) || line[after] == '_';
        if (starts && ends) {
            return true;
        }
    }
    return false;
}

// What a file and its test share: `foo` of `src/foo.cpp`, `tests/foo_test.cpp`, `test_foo.py`,
// `foo.spec.ts`. Empty when too short to tell anything.
std::string stem(std::string_view path) {
    auto name = lower(path.substr(path.rfind('/') + 1));
    name.resize(std::min(name.find('.', 1), name.size()));
    for (const std::string_view mark : {"_test", "_spec", "-test", "-spec"}) {
        if (name.ends_with(mark)) {
            name.resize(name.size() - mark.size());
        }
    }
    if (name.starts_with("test_")) {
        name.erase(0, 5);
    }
    return name.size() >= 3 ? name : std::string{};
}

bool names_outage(std::string_view line) {
    static constexpr std::array<std::string_view, 21> kMarks{"toomanyrequests",
                                                             "pull rate limit",
                                                             "rate limit exceeded",
                                                             "error response from daemon",
                                                             "tls handshake timeout",
                                                             "connection reset by peer",
                                                             "connection timed out",
                                                             "network is unreachable",
                                                             "temporary failure in name resolution",
                                                             "could not resolve host",
                                                             "econnreset",
                                                             "etimedout",
                                                             "502 bad gateway",
                                                             "503 service unavailable",
                                                             "504 gateway",
                                                             "error: 502",
                                                             "error: 503",
                                                             "error: 504",
                                                             "received a shutdown signal",
                                                             "lost communication with the server",
                                                             "no space left on device"};
    // A server the tests start themselves is the change's own.
    return !line.contains("localhost") && !line.contains("127.0.0.1") &&
           std::ranges::any_of(kMarks, [&line](auto mark) { return line.contains(mark); });
}

// A new version of a dependency breaks files the PR never touched.
bool sets_dependencies(std::string_view path) {
    static constexpr std::array<std::string_view, 21> kNames{
        "package.json",   "package-lock.json", "pnpm-lock.yaml",   "yarn.lock",  "bun.lock",
        "bun.lockb",      "cargo.toml",        "cargo.lock",       "go.mod",     "go.sum",
        "pyproject.toml", "uv.lock",           "poetry.lock",      "gemfile",    "gemfile.lock",
        "composer.json",  "composer.lock",     "requirements.txt", "vcpkg.json", "pom.xml",
        "build.gradle"};
    return std::ranges::contains(kNames, lower(path.substr(path.rfind('/') + 1)));
}

// Compilers, linters and test runners name the file some lines before or after the error.
constexpr std::size_t kAround = 12;

} // namespace

Blame blame(std::string_view log, const std::vector<std::string>& changed) {
    std::deque<std::string> before; // the last lines not yet in `around`
    std::vector<std::string> around;
    std::vector<std::string> errors;
    std::size_t after = 0;
    while (!log.empty()) {
        const auto nl = log.find('\n');
        const auto line = strip_stamp(log.substr(0, nl));
        log = nl == std::string_view::npos ? std::string_view{} : log.substr(nl + 1);
        auto low = lower(line);
        // "##[error]Process completed with exit code 1." ends every failed step: it says nothing
        // about why.
        const bool end_of_step = low.contains("##[error]") && low.contains("exit code");
        // jest and Go name the file on a line of `FAIL` alone, rustfmt after "Diff in".
        const bool tells = interesting(line) || names(line, "FAIL") ||
                           low.starts_with("diff in ") || names_outage(low);
        if (!end_of_step && tells) {
            errors.push_back(low);
            after = kAround + 1;
            around.insert(around.end(), before.begin(), before.end());
            before.clear();
        }
        if (after > 0) {
            --after;
            around.push_back(std::move(low));
        } else {
            before.push_back(std::move(low));
            if (before.size() > kAround) {
                before.pop_front();
            }
        }
    }
    if (errors.empty()) {
        return Blame::change;
    }
    const auto named_in = [&changed](const std::vector<std::string>& lines) {
        return std::ranges::any_of(changed, [&lines](const std::string& path) {
            const auto name = stem(path);
            return name.empty() || std::ranges::any_of(lines, [&name](const std::string& line) {
                       return names(line, name);
                   });
        });
    };
    if (names_outage(errors.back())) {
        return named_in(errors) ? Blame::change : Blame::infrastructure;
    }
    return changed.empty() || named_in(around) || std::ranges::any_of(changed, sets_dependencies)
               ? Blame::change
               : Blame::unrelated;
}

asio::awaitable<ToolResult> pr_logs_action(const Args& args, Ctx& ctx) {
    auto* gh = ctx.services.gh;
    const auto filter = opt_str(args, "job");
    std::vector<FailedJob> jobs;
    std::string header;
    std::string elsewhere; // checks of other services: GitHub has no log of them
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
            if (wanted && c.run_id != 0) {
                jobs.push_back(FailedJob{.run_id = c.run_id, .id = c.job_id, .name = c.name});
            } else if (wanted) {
                elsewhere += std::format("\n\n== {} (not GitHub Actions: no log here)\n{}{}",
                                         c.name,
                                         c.title.empty() ? "it says nothing more" : c.title,
                                         c.link.empty() ? "" : "\ndetails: " + c.link);
            }
        }
    }
    if (jobs.empty() && elsewhere.empty()) {
        co_return ok(std::format(
            "{}: no {} jobs with logs", header, filter.empty() ? "failed" : "matching"));
    }
    std::string out = header;
    const auto dir = ctx.scratch_dir / "ci";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    for (const auto& job : jobs) {
        auto log = co_await run_raw(
            *gh, std::format("repos/{{owner}}/{{repo}}/actions/jobs/{}/logs", job.id), ctx.cwd);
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
        } else if (auto w = write_private(path, *log); !w) {
            out += "\nfull log not saved: " + w.error();
        } else {
            out += "\nfull log: " + path.string();
        }
    }
    co_return ok(out + elsewhere);
}

} // namespace lol::tools::forge
