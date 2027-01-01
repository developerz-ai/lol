#include "lol/tools/forge/verdict.hpp"

#include "lol/config/scrub.hpp"
#include "lol/tools/forge/gh.hpp"
#include "lol/tools/forge/review_text.hpp"
#include "lol/tools/result.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <iterator>
#include <set>
#include <utility>

namespace lol::tools::forge {

namespace json = boost::json;
using std::chrono::duration_cast;
using std::chrono::seconds;

std::string_view to_string(Verdict v) noexcept {
    switch (v) {
    case Verdict::green:
        return "green";
    case Verdict::pending:
        return "pending";
    case Verdict::failing:
        return "failing";
    case Verdict::infra:
        return "infra";
    case Verdict::threads:
        return "threads";
    case Verdict::unmergeable:
        return "unmergeable";
    case Verdict::stalled:
        return "stalled";
    case Verdict::billing:
        return "blocked: billing";
    case Verdict::no_ci:
        return "no_ci";
    }
    return "pending";
}

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// GitHub's own refusal ("The job was not started because your account is locked due to a billing
// issue", "… recent account payments have failed or your spending limit needs to be increased"),
// never a word in a lint message such as "payment.cpp: unused variable".
bool names_billing(std::string_view text) {
    static constexpr std::array<std::string_view, 4> kMarkers{
        "billing", "spending limit", "account is locked", "payment"};
    const auto l = lower(text);
    return l.contains("job was not started because") &&
           std::ranges::any_of(kMarkers, [&l](std::string_view m) { return l.contains(m); });
}

std::string join_names(const std::vector<const Check*>& checks, std::size_t max = 8) {
    std::string out;
    for (std::size_t i = 0; i < checks.size() && i < max; ++i) {
        out += i == 0 ? "" : ", ";
        out += checks[i]->name;
    }
    if (checks.size() > max) {
        out += std::format(" (+{} more)", checks.size() - max);
    }
    return out;
}

std::string join(const std::vector<std::string>& names) {
    std::string out;
    for (const auto& name : names) {
        out += (out.empty() ? "" : ", ") + name;
    }
    return out;
}

std::string human(seconds s) {
    const auto n = s.count();
    if (n < 60) {
        return std::format("{}s", n);
    }
    if (n < 3600) {
        return std::format("{}m{:02}s", n / 60, n % 60);
    }
    return std::format("{}h{:02}m", n / 3600, (n % 3600) / 60);
}

std::optional<int> num(std::string_view s, std::size_t pos, std::size_t len) {
    if (pos + len > s.size()) {
        return std::nullopt;
    }
    int v = 0;
    const auto* b = s.data() + pos;
    const auto r = std::from_chars(b, b + len, v);
    if (r.ec != std::errc{} || r.ptr != b + len) {
        return std::nullopt;
    }
    return v;
}

CheckState check_run_state(std::string_view status, std::string_view conclusion) {
    if (status != "COMPLETED") {
        return CheckState::pending;
    }
    if (conclusion == "SUCCESS" || conclusion == "NEUTRAL") {
        return CheckState::success;
    }
    if (conclusion == "SKIPPED") {
        return CheckState::skipped;
    }
    // FAILURE, CANCELLED, TIMED_OUT, ACTION_REQUIRED, STARTUP_FAILURE, and STALE: GitHub marks a
    // check STALE when it never completed in time, so it never passed and must block green.
    return CheckState::failure;
}

CheckState status_context_state(std::string_view state) {
    if (state == "SUCCESS") {
        return CheckState::success;
    }
    if (state == "PENDING" || state == "EXPECTED") {
        return CheckState::pending;
    }
    return CheckState::failure; // FAILURE, ERROR
}

std::int64_t int_at(const json::value& v, std::initializer_list<std::string_view> path) {
    const auto* p = at(v, path);
    return p != nullptr && p->is_int64() ? p->as_int64() : 0;
}

// The login of the bot that wrote `what` (a review or comment by its author, a commit status by its
// creator), else empty. It equals the app's slug in GraphQL; REST adds "[bot]", stripped here so
// that neither form is ever missed.
std::string bot_login(const json::value& what, std::string_view by = "author") {
    if (str_at(what, {by, "__typename"}) != "Bot") {
        return {};
    }
    auto login = str_at(what, {by, "login"});
    constexpr std::string_view kSuffix = "[bot]";
    if (login.ends_with(kSuffix)) {
        login.resize(login.size() - kSuffix.size());
    }
    return login;
}

struct BotReview {
    std::string login;
    std::string oid; // the commit it reviewed
};

const json::value& at_or_null(const json::value& v, std::string_view key) {
    static const json::value none;
    const auto* p = at(v, {key});
    return p != nullptr ? *p : none;
}

const json::array& nodes_of(const json::value& v, std::string_view list) {
    static const json::array empty;
    const auto* nodes = at(v, {list, "nodes"});
    return nodes != nullptr && nodes->is_array() ? nodes->as_array() : empty;
}

// GitHub holds more of this list than the response does.
bool cut_short(const json::value& list) {
    const auto* more = at(list, {"pageInfo", "hasNextPage"});
    return more != nullptr && more->is_bool() && more->as_bool();
}

// An answer in a thread: GitHub wraps each in a review of its own, of the current head.
bool only_reply(const json::value& review) {
    const auto& comments = nodes_of(review, "comments");
    return !comments.empty() && !str_at(comments.front(), {"replyTo", "id"}).empty();
}

// The reviews in `list` (latestReviews or said) of a PR by bots.
std::vector<BotReview> bot_reviews(const json::value& pr, std::string_view list) {
    std::vector<BotReview> out;
    for (const auto& r : nodes_of(pr, list)) {
        auto login = bot_login(r);
        if (login.empty() || only_reply(r)) {
            continue;
        }
        out.push_back({.login = std::move(login), .oid = str_at(r, {"commit", "oid"})});
    }
    return out;
}

// The check of `bot`'s own on this head: one that still runs, else a SUCCESS, when it has one.
// Never a job of a workflow: where a bot reviews as github-actions, its build is no review.
const Check* own_check(const PrFacts& f, std::string_view bot) {
    const Check* own = nullptr;
    for (const auto& c : f.checks) {
        if (c.app != bot || c.run_id != 0) {
            continue;
        }
        if (c.state == CheckState::pending) {
            return &c;
        }
        if (own == nullptr || c.conclusion == "SUCCESS") {
            own = &c;
        }
    }
    return own;
}

// A review bot's own check (an app's, not a workflow job: where a bot reviews as github-actions,
// its build is CI). Never waited for: a merge needs CI and resolved threads, not a review.
bool is_reviewers_own(const PrFacts& f, const Check& c) {
    return c.run_id == 0 && !c.app.empty() && std::ranges::contains(f.bots_here, c.app);
}

// By then the runs of a push are registered: of 143 heads in four repositories 142 had their first
// within 70 s of another app's check, half of them within 5 s.
constexpr auto kWorkflowsDue = std::chrono::minutes(3);

// The checks themselves tell that this head is no fresh push, also to a lol that sees it for the
// first time: the oldest came long ago, and the PR was open by then.
bool long_there(const PrFacts& f, TimePoint now) {
    const auto old = [now](const std::optional<TimePoint>& at) {
        return at && now - *at > kNoChecksStall;
    };
    return old(f.opened) &&
           std::ranges::any_of(f.checks, [&old](const Check& c) { return old(c.started); });
}

// From kLastRound on: a reviewer that finds something new every time must not keep a run going.
std::string round_note(const PrFacts& f) {
    return f.review_rounds < kLastRound
               ? std::string()
               : std::format(". {} heads were reviewed already: fix only what breaks normal use "
                             "(correctness, security, data loss), answer and resolve the rest, and "
                             "list it in the report",
                             f.review_rounds);
}

using ReviewOf = std::pair<std::string, std::string>; // bot, commit

// The first line of `body`, cut: enough to know what it is about.
std::string first_words(std::string_view body, const config::Scrubber* known) {
    constexpr std::size_t kMost = 160;
    const auto shown = config::first_bytes(body.substr(0, body.find('\n')), kMost, known);
    return std::format("{}{}", shown, shown.size() < body.size() ? " …" : "");
}

// A person of the repository, not the PR's author, wrote it, and it has no answer.
bool wants_answer(const ConversationComment& c, std::string_view opener) {
    return c.insider && !c.bot && !c.ours && !c.answered && !c.hidden && !c.body.empty() &&
           !c.id.empty() && c.author != opener;
}

// Reads what was written on this PR into `f`: which bots will not review this head, which were here
// at all, and who said something outside threads. Returns the reviews that are nothing but a
// refusal or a placeholder.
std::set<ReviewOf> read_words(const json::value& pr, PrFacts& f) {
    const auto is_mine = [](const json::value& by) {
        const auto* own = at(by, {"viewerDidAuthor"});
        return own != nullptr && own->is_bool() && own->as_bool();
    };
    const auto hear = [&](const json::value& by, std::string_view body) {
        if ((!is_mine(by) || !bot_login(by).empty()) && !visible_text(body).empty()) {
            const auto login = str_at(by, {"author", "login"});
            f.outside.insert(login.empty() ? "ghost" : login);
        }
    };
    const auto refused = [&f](const std::string& login, std::string why) {
        f.refusals.emplace_back(login, std::move(why));
    };
    std::set<ReviewOf> real;
    std::set<ReviewOf> empty;
    for (const auto& r : nodes_of(pr, "said")) {
        const auto login = bot_login(r);
        const auto body = str_at(r, {"body"});
        if (login.empty()) {
            hear(r, body);
            continue;
        }
        if (only_reply(r)) {
            continue;
        }
        const auto oid = str_at(r, {"commit", "oid"});
        auto why = refusal(body);
        if (why.empty() && !in_progress(body)) {
            real.emplace(login, oid);
            hear(r, body);
            continue;
        }
        empty.emplace(login, oid);
        if (!why.empty() && oid == f.head_sha) {
            refused(login, std::move(why));
        }
    }
    std::vector<std::string> commented;
    const auto& comments = nodes_of(pr, "comments");
    auto conversation = conversation_of(comments);
    mark_answered(conversation);
    const auto opener = str_at(pr, {"author", "login"});
    f.unanswered = unanswered_of(conversation, opener, f.known);
    for (std::size_t i = 0; i < comments.size(); ++i) {
        const auto& c = comments[i];
        const auto& comment = conversation[i];
        if (comment.answered || comment.hidden) {
            continue; // dealt with
        }
        const auto login = bot_login(c);
        const auto body = str_at(c, {"body"});
        const auto written = parse_time(str_at(c, {"updatedAt"}));
        // What a bot said about an earlier head says nothing about this one.
        const bool current = !written || !f.head_committed || *written >= *f.head_committed;
        if (login.empty()) {
            if (!wants_answer(comment, opener)) {
                hear(c, body);
            }
        } else if (auto why = refusal(body); !why.empty()) {
            const auto* own = own_check(f, login);
            const bool came_later = own != nullptr && own->run_id == 0 &&
                                    own->conclusion == "SUCCESS" && refusal(own->title).empty() &&
                                    written &&
                                    (own->completed ? own->completed : own->started) > written;
            if (current && !came_later && !is_mine(c)) { // lol may say why it reviewed instead
                refused(login, std::move(why));
            }
        } else if (in_progress(body)) {
            continue; // a placeholder: no review yet, and nothing waits for it
        } else {
            commented.push_back(login);
            if (speaks_of_review(body)) { // not coverage or a preview link
                hear(c, body);
            }
        }
    }
    for (const auto& c : f.checks) {
        if (auto why = refusal(c.title); !c.app.empty() && !why.empty()) {
            f.refusals.emplace_back(c.app, std::move(why));
        }
    }
    // "Review failed" beside "usage limit reached": a comment is a review only without a refusal.
    std::ranges::copy_if(commented, std::back_inserter(f.bots_here), [&f](const auto& login) {
        return !std::ranges::contains(
            f.refusals, login, &std::pair<std::string, std::string>::first);
    });
    std::erase_if(empty, [&real](const ReviewOf& r) { return real.contains(r); });
    return empty;
}

// What the merge queue's last drop says: "the merge queue dropped this head (failed_checks: test
// (linux); pr {action: \"logs\", run: 7})", or "… this PR at …" when GitHub names no head. Empty
// for a drop of an earlier head.
std::string dropped_for(const json::value& drop, const PrFacts& f) {
    // The queue tests a commit of its own, made of the base and the head: both are its parents,
    // unless the queue squashes or rebases. Then the event names no head.
    const auto& group = at_or_null(drop, "beforeCommit");
    const auto& parents = nodes_of(group, "parents");
    const auto when = parse_time(str_at(drop, {"createdAt"}));
    const bool named = parents.size() > 1;
    const bool ours = std::ranges::any_of(
        parents, [&f](const json::value& p) { return str_at(p, {"oid"}) == f.head_sha; });
    if (named ? !ours : !when || (f.head_committed && *f.head_committed >= *when)) {
        return {};
    }
    std::vector<std::string> failed;
    std::int64_t run = 0;
    for (const auto& check : nodes_of(at_or_null(group, "statusCheckRollup"), "contexts")) {
        if (check_run_state("COMPLETED", str_at(check, {"conclusion"})) == CheckState::failure &&
            !str_at(check, {"name"}).empty()) {
            failed.push_back(str_at(check, {"name"}));
            run = run != 0 ? run : int_at(check, {"checkSuite", "workflowRun", "databaseId"});
        }
    }
    constexpr std::size_t kNamed = 4;
    failed.resize(std::min(failed.size(), kNamed));
    const auto why =
        std::format("{}{}{}",
                    str_at(drop, {"reason"}),
                    failed.empty() ? "" : ": " + join(failed),
                    run == 0 ? "" : std::format("; pr {{action: \"logs\", run: {}}}", run));
    return named ? std::format("the merge queue dropped this head ({})", why)
                 : std::format(
                       "the merge queue dropped this PR at {:%F %H:%M} UTC ({}), and GitHub "
                       "does not say at which head: if you pushed since, it was an earlier one",
                       std::chrono::floor<std::chrono::minutes>(*when),
                       why);
}

} // namespace

std::vector<Unanswered> unanswered_of(std::span<const ConversationComment> comments,
                                      std::string_view opener,
                                      const config::Scrubber* known) {
    std::vector<Unanswered> out;
    for (const auto& c : comments) {
        if (wants_answer(c, opener)) {
            out.push_back({.id = c.id,
                           .updated = c.updated,
                           .author = c.author,
                           .said = first_words(c.body, known)});
        }
    }
    return out;
}

Check check_from_json(const json::value& node) {
    Check c;
    if (str_at(node, {"__typename"}) == "StatusContext") {
        c.name = str_at(node, {"context"});
        c.conclusion = str_at(node, {"state"});
        c.state = status_context_state(c.conclusion);
        c.started = parse_time(str_at(node, {"createdAt"}));
        c.app = bot_login(node, "creator");
        c.title = str_at(node, {"description"});
        c.link = str_at(node, {"targetUrl"});
        return c;
    }
    c.name = str_at(node, {"name"});
    c.app = str_at(node, {"checkSuite", "app", "slug"});
    c.title = str_at(node, {"title"});
    c.link = str_at(node, {"detailsUrl"});
    const auto status = str_at(node, {"status"});
    c.conclusion = str_at(node, {"conclusion"});
    c.state = check_run_state(status, c.conclusion);
    if (c.conclusion.empty()) {
        c.conclusion = status;
    }
    c.started = parse_time(str_at(node, {"startedAt"}));
    c.completed = parse_time(str_at(node, {"completedAt"}));
    if (const auto* notes = at(node, {"annotations", "nodes"});
        notes != nullptr && notes->is_array()) {
        for (const auto& a : notes->as_array()) {
            if (auto m = str_at(a, {"message"}); !m.empty()) {
                c.annotations.push_back(std::move(m));
            }
        }
    }
    c.job_id = int_at(node, {"databaseId"});
    c.run_id = int_at(node, {"checkSuite", "workflowRun", "databaseId"});
    // GitHub counts no steps for a check another app posted: that is not a job that never ran.
    if (const auto* steps = at(node, {"steps", "totalCount"});
        c.run_id != 0 && steps != nullptr && steps->is_int64()) {
        c.steps = static_cast<int>(steps->as_int64());
    }
    c.workflow = str_at(node, {"checkSuite", "workflowRun", "workflow", "name"});
    c.workflow_id = int_at(node, {"checkSuite", "workflowRun", "workflow", "databaseId"});
    c.event = str_at(node, {"checkSuite", "workflowRun", "event"});
    return c;
}

void drop_superseded(std::vector<Check>& checks) {
    // Newer: started later, else the higher id (GitHub's ids only grow).
    const auto newer = [](const Check& a, const Check& b) {
        if (a.started && b.started && *a.started != *b.started) {
            return *a.started > *b.started;
        }
        return a.job_id > b.job_id;
    };
    // `later` re-ran `c`: the same check in a newer workflow run (or a status context posted
    // again). Two jobs of one run that share a name stay both: GitHub's rollup names no attempt,
    // so a job that ran after the other (a matrix with max-parallel: 1) is no proof of a re-run.
    const auto replaces = [&newer](const Check& later, const Check& c) {
        return later.name == c.name && later.workflow == c.workflow &&
               later.workflow_id == c.workflow_id && later.event == c.event && later.app == c.app &&
               (c.run_id == 0 || later.run_id != c.run_id) && newer(later, c);
    };
    std::vector<bool> keep(checks.size(), true);
    for (std::size_t i = 0; i < checks.size(); ++i) {
        for (std::size_t j = 0; j < checks.size() && keep[i]; ++j) {
            keep[i] = j == i || !replaces(checks[j], checks[i]);
        }
    }
    std::size_t out = 0;
    for (std::size_t i = 0; i < checks.size(); ++i) {
        if (keep[i]) {
            if (out != i) {
                checks[out] = std::move(checks[i]);
            }
            ++out;
        }
    }
    checks.resize(out);
}

void set_refused_apart(PrFacts& f) {
    // The whole title, as a review bot writes it: a build that failed for want of quota has the
    // same words in it, and then no test ran.
    static constexpr std::array<std::string_view, 3> kNoQuota{
        "review rate limited", "review limit reached", "review limit exceeded"};
    for (auto& c : f.checks) {
        if (c.state != CheckState::failure || c.run_id != 0 || c.app.empty() ||
            c.app == "github-actions") {
            continue;
        }
        if (std::ranges::contains(kNoQuota, lower(c.title))) {
            c.state = CheckState::refused;
        }
    }
}

std::optional<TimePoint> parse_time(std::string_view iso) {
    // YYYY-MM-DDTHH:MM:SS[.fff](Z|+00:00)
    if (iso.size() < 19 || iso[4] != '-' || iso[7] != '-' || (iso[10] != 'T' && iso[10] != ' ') ||
        iso[13] != ':' || iso[16] != ':') {
        return std::nullopt;
    }
    const auto y = num(iso, 0, 4);
    const auto mo = num(iso, 5, 2);
    const auto d = num(iso, 8, 2);
    const auto h = num(iso, 11, 2);
    const auto mi = num(iso, 14, 2);
    const auto s = num(iso, 17, 2);
    if (!y || !mo || !d || !h || !mi || !s) {
        return std::nullopt;
    }
    const std::chrono::year_month_day ymd{std::chrono::year(*y),
                                          std::chrono::month(static_cast<unsigned>(*mo)),
                                          std::chrono::day(static_cast<unsigned>(*d))};
    if (!ymd.ok() || *h > 23 || *mi > 59 || *s > 60) {
        return std::nullopt;
    }
    return std::chrono::sys_days(ymd) + std::chrono::hours(*h) + std::chrono::minutes(*mi) +
           seconds(*s);
}

Decision decide(const PrFacts& f, TimePoint now) {
    if (f.state == "MERGED") {
        return {.verdict = Verdict::green, .reason = "already merged"};
    }
    if (f.state == "CLOSED") {
        return {.verdict = Verdict::unmergeable,
                .reason = std::format("the PR is closed: `gh pr reopen {}`, or open a new one with "
                                      "pr_write {{action: \"create\"}}",
                                      f.number)};
    }
    if (f.queued) {
        if (f.queued_at && now - *f.queued_at > kPendingStall) {
            return {.verdict = Verdict::stalled,
                    .reason = std::format("in the merge queue for more than 2 h ({}): nothing to "
                                          "do from here, report it",
                                          f.queue_state)};
        }
        return {.verdict = Verdict::pending,
                .reason = std::format("in the merge queue ({}): GitHub merges it when the queue's "
                                      "own checks pass",
                                      f.queue_state)};
    }
    for (const auto& c : f.checks) {
        for (const auto& a : c.annotations) {
            if (names_billing(a)) {
                return {.verdict = Verdict::billing,
                        .reason = std::format("{} names a billing/account lock: {}",
                                              c.name,
                                              config::first_bytes(a, 160, f.known))};
            }
        }
    }
    if (f.mergeable == "CONFLICTING" || f.merge_state == "DIRTY") {
        return {.verdict = Verdict::unmergeable,
                .reason = "merge conflicts with the base branch: merge the base branch in and "
                          "resolve them"};
    }
    std::vector<const Check*> failed;
    std::vector<const Check*> running;
    std::vector<const Check*> waiting;
    const bool ran = std::ranges::any_of(
        f.checks, [](const Check& c) { return c.run_id != 0 && c.conclusion == "SUCCESS"; });
    for (const auto& c : f.checks) {
        if (c.state == CheckState::failure) {
            failed.push_back(&c);
        } else if (c.state == CheckState::pending && c.conclusion == "WAITING" && ran) {
            waiting.push_back(&c); // for an approval, as of a deployment: GitHub knows if it counts
        } else if (c.state == CheckState::pending && !is_reviewers_own(f, c)) {
            running.push_back(&c); // a review bot's own check is never waited for
        }
    }
    if (!failed.empty()) {
        const bool never_ran =
            std::ranges::all_of(failed, [](const Check* c) { return c->steps == 0; });
        if (never_ran) {
            return {.verdict = Verdict::infra,
                    .reason = std::format("{} failed job(s) recorded zero steps (never ran): {}",
                                          failed.size(),
                                          join_names(failed))};
        }
        return {.verdict = Verdict::failing,
                .reason = std::format("{} failed: {}. Why: pr {{action: \"logs\"}}",
                                      failed.size(),
                                      join_names(failed))};
    }
    // Before what still runs: an answer or a fix does not need its result, and a fix restarts it.
    if (f.unresolved_threads > 0) {
        return {.verdict = Verdict::threads,
                .reason = std::format("{} unresolved review thread(s){}{}",
                                      f.unresolved_threads,
                                      running.empty()
                                          ? std::string()
                                          : std::format("; {} check(s) still run", running.size()),
                                      round_note(f))};
    }
    if (!f.unapproved.empty()) {
        return {.verdict = Verdict::stalled,
                .reason = std::format(
                    "{} did not run: GitHub waits for a maintainer to allow workflows of a first "
                    "contribution. Report it; asked to land this PR, read its diff first, then "
                    "allow each run: `gh api -X POST "
                    "repos/{{owner}}/{{repo}}/actions/runs/<id>/approve` (ids: `gh run list "
                    "--commit {}`)",
                    join(f.unapproved),
                    f.head_sha)};
    }
    // The stall clocks start when lol first saw this head, not when it was committed: an old
    // commit pushed (or a PR opened on it) just now has had no time to register checks.
    const auto head_since = f.head_seen ? f.head_seen : f.head_committed;
    if (!running.empty()) {
        std::optional<TimePoint> earliest;
        for (const auto* c : running) {
            const auto since = c->started ? c->started : head_since;
            if (since && (!earliest || *since < *earliest)) {
                earliest = since;
            }
        }
        if (earliest && now - *earliest > kPendingStall) {
            return {.verdict = Verdict::stalled,
                    .reason = std::format("pending for more than 2 h: {}. A runner may be missing: "
                                          "see `gh run list --commit {}`, cancel and re-run what "
                                          "hangs, or report it",
                                          join_names(running),
                                          f.head_sha)};
        }
        return {.verdict = Verdict::pending,
                .reason = std::format("{} running: {}", running.size(), join_names(running))};
    }
    // A job that `needs` another is no check before that one is over: between the two nothing runs,
    // and all there is has passed.
    const auto between = std::ranges::find_if(f.open_runs, [&f](const OpenRun& run) {
        return std::ranges::none_of(f.checks, [&run](const Check& c) {
            return c.run_id == run.id && c.state == CheckState::pending;
        });
    });
    if (between != f.open_runs.end()) {
        auto since = between->since ? between->since : head_since;
        for (const auto& c : f.checks) {
            if (c.run_id == between->id) {
                since = std::max(since, c.completed);
            }
        }
        if (since && now - *since > kPendingStall) {
            return {.verdict = Verdict::stalled,
                    .reason = std::format("workflow {} is not over, and none of its jobs has run "
                                          "for more than 2 h: see `gh run view {}`, cancel and "
                                          "re-run it, or report it",
                                          between->workflow,
                                          between->id)};
        }
        return {.verdict = Verdict::pending,
                .reason = std::format("workflow {} is not over: its next job is still to come",
                                      between->workflow)};
    }
    if (f.checks.empty() && f.no_ci) {
        return {.verdict = Verdict::no_ci,
                .reason = "no CI here, so no verdict: the PR stays open; add a workflow and "
                          "wait for green on its head"};
    }
    // What another app posts (a review bot, a DCO or CLA check) is there before any workflow is,
    // and says nothing about CI: alone it counts only once a workflow would have come (it may be
    // the CI of another service), a review bot's only when nothing did for 15 min and when it
    // passed.
    const bool settled = (head_since && now - *head_since > kNoChecksStall) || long_there(f, now);
    const bool any_passed = std::ranges::any_of(
        f.checks, [](const Check& c) { return c.state == CheckState::success; });
    const bool only_bots = std::ranges::all_of(f.checks, [&f](const Check& c) {
        return c.state == CheckState::refused || is_reviewers_own(f, c);
    });
    const bool too_early = f.has_workflows && !f.workflow_seen && !settled &&
                           !(head_since && now - *head_since > kWorkflowsDue);
    if (too_early || (only_bots && !(settled && any_passed))) {
        std::vector<const Check*> there;
        for (const auto& c : f.checks) {
            there.push_back(&c);
        }
        const auto alone = there.empty() ? std::string()
                           : only_bots
                               ? std::format(" (but {}, a review bot's own)", join_names(there))
                               : std::format(" (no workflow yet, only {})", join_names(there));
        if (settled) {
            return {.verdict = Verdict::stalled,
                    .reason = std::format(
                        "no checks registered for 15 min{}: no workflow runs for this change (a "
                        "path or branch filter, or Actions is off). Start one that has "
                        "workflow_dispatch, `gh workflow run <file> --ref {}`, or report that the "
                        "PR has no verdict",
                        alone,
                        f.head_ref.empty() ? "<branch>" : f.head_ref)};
        }
        return {.verdict = Verdict::pending,
                .reason = std::format("waiting for checks to register{}", alone)};
    }
    if (f.mergeable == "UNKNOWN" || f.merge_state == "UNKNOWN") {
        if (f.unknown_since && now - *f.unknown_since > kPendingStall) {
            return {.verdict = Verdict::stalled,
                    .reason = "GitHub has been computing mergeability for more than 2 h: a push "
                              "makes it start again, or report it"};
        }
        return {.verdict = Verdict::pending, .reason = "GitHub is still computing mergeability"};
    }
    if (f.draft || f.merge_state == "DRAFT") {
        return {.verdict = Verdict::unmergeable, .reason = "draft PR: mark it ready (gh pr ready)"};
    }
    if (f.review_decision == "CHANGES_REQUESTED") {
        return {.verdict = Verdict::threads,
                .reason = std::format(
                    "{} requested changes, and no thread is open: do what the review asks (pr "
                    "{{action: \"threads\"}}), push, ask for another look (`gh pr edit {} "
                    "--add-reviewer <login>`), and report whom it waits for",
                    f.changes_by.empty() ? std::string("a reviewer") : join(f.changes_by),
                    f.number)};
    }
    if (f.merge_state == "BEHIND") { // the last word before green: updating restarts every check
        return {.verdict = Verdict::unmergeable,
                .reason = "behind the base branch: pr_write {action: \"merge\"} will merge the "
                          "base branch in and start the checks again"};
    }
    if (f.checks_incomplete) { // fetch_status pages every context; a rollup still cut short
        return {.verdict = Verdict::unmergeable,
                .reason = "the check list could not be read in full; no verdict from part of it"};
    }
    // CI is green and every thread resolved: that is enough. A rule GitHub still holds against the
    // merge (a required review) is the admin merge's business (pr_write merge).
    std::string rule;
    if (f.review_decision == "REVIEW_REQUIRED") {
        rule = "a required review (REVIEW_REQUIRED)";
    } else if (f.merge_state == "BLOCKED") {
        rule = "a branch rule (BLOCKED)";
    }
    // Counted by what each is: a review bot's own check that still runs has not passed.
    const auto count = [&f](CheckState state) {
        return static_cast<std::size_t>(std::ranges::count(f.checks, state, &Check::state));
    };
    const auto good = count(CheckState::success);
    const auto skipped = count(CheckState::skipped);
    auto reason =
        good == 0
            ? std::format("{} skipped, none ran; mergeable. Say so in the report", skipped)
            : std::format("{}{} checks passed{}; mergeable",
                          good == f.checks.size() ? "all " : "",
                          good,
                          skipped == 0 ? std::string() : std::format(", {} skipped", skipped));
    if (!waiting.empty()) {
        reason += std::format(". Not run, as it waits for an approval or a timer: {}. Say so in "
                              "the report",
                              join_names(waiting));
    }
    for (const auto& c : f.checks) {
        if (c.state == CheckState::refused) {
            reason += std::format(". Not counted: {}, which did not look at the change (\"{}\")",
                                  c.name,
                                  first_words(c.title, f.known));
        }
    }
    if (!rule.empty() && f.required_checks) {
        const auto refused = std::ranges::find_if(f.checks, [&f](const Check& c) {
            return c.state == CheckState::refused &&
                   std::ranges::contains(*f.required_checks, c.name);
        });
        if (refused != f.checks.end()) {
            return {.verdict = Verdict::stalled,
                    .reason = std::format(
                        "{} is a required check of {}, and it did not look at the change: \"{}\". "
                        "GitHub refuses the merge until it passes, and no push helps: ask it again "
                        "when its limit is over, or report the PR as open for this",
                        refused->name,
                        f.base_ref,
                        first_words(refused->title, f.known))};
        }
        std::vector<std::string_view> missing;
        for (const auto& name : *f.required_checks) {
            const bool passed = std::ranges::any_of(f.checks, [&](const Check& c) {
                return c.name == name &&
                       (c.state == CheckState::success || c.state == CheckState::skipped);
            });
            if (!passed) {
                missing.emplace_back(name);
            }
        }
        if (!missing.empty()) {
            std::string names;
            for (const auto name : missing) {
                names += names.empty() ? "" : ", ";
                names += name;
            }
            if (head_since && now - *head_since > kNoChecksStall) {
                return {.verdict = Verdict::stalled,
                        .reason = std::format(
                            "required check(s) never reported on this head for 15 min: {}. No "
                            "workflow posts them for this change (a path filter, or a renamed "
                            "job): report it, the merge never goes past them",
                            names)};
            }
            return {.verdict = Verdict::pending,
                    .reason =
                        std::format("required check(s) not reported on this head yet: {}", names)};
        }
    }
    if (!f.dropped.empty()) {
        reason += std::format(". But {}. Find out why first. "
                              "Not the change's fault: pr_write merge queues it again; else merge "
                              "{} into the branch, fix, push",
                              f.dropped,
                              f.base_ref);
    }
    if (!rule.empty()) {
        reason +=
            std::format(". GitHub still holds {} against it: pr_write merge merges past it as "
                        "an admin when you are one",
                        rule);
    }
    return {.verdict = Verdict::green, .reason = std::move(reason), .rule = std::move(rule)};
}

Past decide_past(PrFacts f, TimePoint now, bool checks, bool reviews) {
    Past out{.left = decide(f, now)};
    // Takes one thing out of the way, in the order decide() looks at them: what it said before is
    // what stood there. `name`: for one whose reason is mostly advice.
    const auto lift = [&](bool let, bool red, auto&& take, std::string_view name = {}) {
        if (!let) {
            return;
        }
        take();
        const auto before = std::exchange(out.left, decide(f, now));
        if (before.verdict == Verdict::green || before.reason == out.left.reason) {
            return;
        }
        const auto end = std::min(before.reason.find("; "), before.reason.find(". "));
        out.passed += out.passed.empty() ? "" : "; ";
        out.passed += name.empty() ? std::string_view(before.reason).substr(0, end) : name;
        out.red = out.red || red;
    };
    const auto passes = [&f](CheckState state) {
        for (auto& c : f.checks) {
            c.state = c.state == state ? CheckState::success : c.state;
        }
    };
    lift(checks, true, [&] { // an account lock
        std::ranges::for_each(f.checks, [](Check& c) { c.annotations.clear(); });
    });
    lift(checks, true, [&] { passes(CheckState::failure); });
    lift(reviews, false, [&] { f.unresolved_threads = 0; });
    checks = checks && (out.red || out.left.verdict != Verdict::pending);
    lift(checks, true, [&] { f.unapproved.clear(); });
    lift(checks, true, [&] { passes(CheckState::pending); });
    lift(checks, true, [&] { f.open_runs.clear(); });
    lift(checks, true, [&] { // none came, or not all are known
        Check passed;
        passed.name = "let pass";
        passed.state = CheckState::success;
        passed.run_id = 1;
        f.checks.assign(1, passed);
        f.required_checks.reset();
        f.checks_incomplete = false;
        f.no_ci = false;
        f.workflow_seen = true;
    });
    const auto who = f.changes_by.empty() ? std::string("a reviewer") : join(f.changes_by);
    lift(
        reviews && f.review_decision == "CHANGES_REQUESTED",
        false,
        [&] { f.review_decision.clear(); },
        who + " requested changes");
    lift(
        out.red && f.merge_state == "BEHIND", // updating it is for its checks alone
        true,
        [&] { f.merge_state = "BLOCKED"; },
        "behind the base branch");
    return out;
}

void read_commit(const json::value& commit, PrFacts& f) {
    f.head_committed = parse_time(str_at(commit, {"committedDate"}));
    const auto& rollup = at_or_null(commit, "statusCheckRollup");
    f.checks_incomplete = cut_short(at_or_null(rollup, "contexts"));
    f.checks_cursor = str_at(rollup, {"contexts", "pageInfo", "endCursor"});
    for (const auto& node : nodes_of(rollup, "contexts")) {
        f.checks.push_back(check_from_json(node));
    }
    for (const auto& suite : nodes_of(commit, "checkSuites")) {
        const auto name = str_at(suite, {"workflowRun", "workflow", "name"});
        // Every app gets a suite with every push, and most stay QUEUED for ever: only a workflow's
        // says that something is to come.
        if (const auto id = int_at(suite, {"workflowRun", "databaseId"}); id != 0) {
            f.workflow_seen = true;
            const auto status = str_at(suite, {"status"});
            if (!status.empty() && status != "COMPLETED" && status != "WAITING") {
                f.open_runs.push_back(
                    {.id = id,
                     .workflow = name,
                     .workflow_id = int_at(suite, {"workflowRun", "workflow", "databaseId"}),
                     .since = parse_time(str_at(suite, {"updatedAt"}))});
            }
        }
        if (str_at(suite, {"conclusion"}) == "ACTION_REQUIRED" && !name.empty() &&
            !std::ranges::contains(f.unapproved, name)) {
            f.unapproved.push_back(name);
        }
    }
}

std::expected<PrFacts, std::string> facts_from_json(const json::value& pr,
                                                    const config::Scrubber* known) {
    if (!pr.is_object()) {
        return std::unexpected(std::string("no pull request in the response"));
    }
    PrFacts f;
    f.known = known;
    if (const auto* n = at(pr, {"number"}); n != nullptr && n->is_int64()) {
        f.number = n->as_int64();
    }
    f.url = str_at(pr, {"url"});
    f.state = str_at(pr, {"state"});
    f.head_sha = str_at(pr, {"headRefOid"});
    f.base_ref = str_at(pr, {"baseRefName"});
    f.head_ref = str_at(pr, {"headRefName"});
    if (const auto* x = at(pr, {"isCrossRepository"}); x != nullptr && x->is_bool()) {
        f.cross_repo = x->as_bool();
    }
    if (const auto* q = at(pr, {"isMergeQueueEnabled"}); q != nullptr && q->is_bool()) {
        f.merge_queue = q->as_bool();
    }
    if (const auto* q = at(pr, {"isInMergeQueue"}); q != nullptr && q->is_bool() && q->as_bool()) {
        f.queued = true;
        f.queued_at = parse_time(str_at(pr, {"mergeQueueEntry", "enqueuedAt"}));
        f.queue_state = std::format("position {}, {}",
                                    int_at(pr, {"mergeQueueEntry", "position"}),
                                    lower(str_at(pr, {"mergeQueueEntry", "state"})));
    }
    if (const auto* rollup = at(pr, {"baseRef", "target", "statusCheckRollup"});
        rollup != nullptr) { // null: neither a check nor a status
        f.base_unchecked = f.state == "OPEN" && rollup->is_null();
    }
    f.merge_sha = str_at(pr, {"mergeCommit", "oid"});
    f.merged = parse_time(str_at(pr, {"mergedAt"}));
    f.mergeable = str_at(pr, {"mergeable"});
    f.merge_state = str_at(pr, {"mergeStateStatus"});
    f.review_decision = str_at(pr, {"reviewDecision"});
    if (const auto* d = at(pr, {"isDraft"}); d != nullptr && d->is_bool()) {
        f.draft = d->as_bool();
    }
    if (const auto* threads = at(pr, {"reviewThreads", "nodes"});
        threads != nullptr && threads->is_array()) {
        for (const auto& t : threads->as_array()) {
            const auto* resolved = at(t, {"isResolved"});
            if (resolved != nullptr && resolved->is_bool() && !resolved->as_bool()) {
                ++f.unresolved_threads;
            }
        }
    }
    f.opened = parse_time(str_at(pr, {"createdAt"}));
    if (const auto& commits = nodes_of(pr, "commits"); !commits.empty()) {
        read_commit(at_or_null(commits.back(), "commit"), f);
    }
    if (const auto& drops = nodes_of(pr, "queueDrops"); !f.queued && !drops.empty()) {
        f.dropped = dropped_for(drops.front(), f);
    }
    for (const auto& r : nodes_of(pr, "latestReviews")) {
        if (str_at(r, {"state"}) == "CHANGES_REQUESTED") {
            f.changes_by.push_back(str_at(r, {"author", "login"}));
        }
    }
    if (f.number == 0 || f.head_sha.empty()) {
        return std::unexpected(std::string("the response has no PR number or head sha"));
    }
    for (const auto& file : nodes_of(pr, "files")) {
        f.changed.push_back(str_at(file, {"path"}));
    }
    if (cut_short(at_or_null(pr, "files"))) {
        f.files_cursor = str_at(pr, {"files", "pageInfo", "endCursor"});
        if (f.files_cursor.empty()) {
            f.changed.clear(); // no way to the rest: not known whole
        }
    }
    f.workflow_seen = f.workflow_seen ||
                      std::ranges::any_of(f.checks, [](const Check& c) { return c.run_id != 0; });
    const auto* workflows = at(pr, {"repository", "workflows"});
    f.has_workflows = (workflows != nullptr && workflows->is_object()) ||
                      std::ranges::any_of(f.changed, [](const std::string& path) {
                          return path.starts_with(".github/workflows/");
                      });
    const auto no_reviews = read_words(pr, f);
    // A review counts as soon as it is there, even before the bot's check registers on the head.
    std::set<std::string> rounds;
    for (const std::string_view list : {"latestReviews", "said"}) {
        for (const auto& r : bot_reviews(pr, list)) {
            if (no_reviews.contains({r.login, r.oid})) {
                continue;
            }
            rounds.insert(r.oid);
            f.bots_here.push_back(r.login);
        }
    }
    f.review_rounds = static_cast<int>(rounds.size());
    return f;
}

std::string render_status(const PrFacts& f, const Decision& d) {
    std::string out = std::format("verdict: {} — {}\npr: #{} ({}) {}\nhead: {}\n",
                                  to_string(d.verdict),
                                  d.reason,
                                  f.number,
                                  f.state,
                                  f.url,
                                  f.head_sha);
    if (f.checks.empty()) {
        out += "checks: none registered\n";
    } else {
        out += "checks:\n";
        for (const auto& c : f.checks) {
            std::string_view mark = "…";
            switch (c.state) {
            case CheckState::success:
                mark = "✓";
                break;
            case CheckState::failure:
                mark = "✗";
                break;
            case CheckState::skipped:
            case CheckState::refused:
                mark = "-";
                break;
            case CheckState::pending:
                break;
            }
            out += std::format("  {} {} · {}", mark, c.name, lower(c.conclusion));
            const bool refused = c.state == CheckState::refused;
            if (refused || (c.state == CheckState::failure &&
                            c.run_id == 0)) { // no log on GitHub: its own words
                out += (c.title.empty() ? "" : " · " + c.title) +
                       (c.link.empty() ? "" : " · " + c.link) +
                       (refused ? " · not counted: its own quota is used up" : "");
            }
            if (c.started && c.completed) {
                out += " · " + human(duration_cast<seconds>(*c.completed - *c.started));
            }
            out += '\n';
        }
    }
    std::vector<const Check*> failed;
    for (const auto& c : f.checks) {
        if (c.state == CheckState::failure) {
            failed.push_back(&c);
        }
    }
    out += std::format("failed jobs: {}\n",
                       failed.empty() ? std::string("none") : join_names(failed, 50));
    out += std::format("mergeable: {} ({})\n",
                       f.mergeable.empty() ? "UNKNOWN" : f.mergeable,
                       f.merge_state.empty() ? "UNKNOWN" : f.merge_state);
    out += std::format("review: {}\n", f.review_decision.empty() ? "none" : f.review_decision);
    out += std::format("unresolved threads: {}", f.unresolved_threads);
    if (f.state == "OPEN" && !f.unanswered.empty()) {
        out += std::format("\nwithout an answer: {} comment(s) on the PR. Do what they ask or say "
                           "why not, with pr_write {{action: \"reply\", pr: {}, replies: "
                           "[{{thread_id, body}}]}}:",
                           f.unanswered.size(),
                           f.number);
        for (const auto& u : f.unanswered) {
            out += std::format("\n- {} {}: {}", u.id, u.author, u.said);
        }
    }
    if (f.state == "OPEN" && !f.outside.empty()) {
        std::string who;
        for (const auto& login : f.outside) {
            who += (who.empty() ? "" : ", ") + login;
        }
        out += std::format("\nsaid outside threads, by {}: findings may be in it, so read it with "
                           "pr {{action: \"threads\"}} before you merge",
                           who);
    }
    return out;
}

} // namespace lol::tools::forge
