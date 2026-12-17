#include "lol/tools/forge/verdict.hpp"

#include "lol/tools/forge/gh.hpp"
#include "lol/tools/forge/review_text.hpp"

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
    case Verdict::unreviewed:
        return "unreviewed";
    case Verdict::stalled:
        return "stalled";
    case Verdict::billing:
        return "blocked: billing";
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

constexpr std::string_view kUnread = "any bot past the first 50 reviewers";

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
    // Its app posted a check or status of its own on that commit, or may have: not all were read.
    bool own_check = false;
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

// The reviews in `list` (latestReviews or reviews) of a PR by bots.
std::vector<BotReview> bot_reviews(const json::value& pr, std::string_view list) {
    std::vector<BotReview> out;
    for (const auto& r : nodes_of(pr, list)) {
        auto login = bot_login(r);
        if (login.empty() || only_reply(r)) {
            continue;
        }
        bool own_check = false;
        if (const auto* suites = at(r, {"commit", "checkSuites"}); suites != nullptr) {
            // GitHub opens an empty suite for every installed app, QUEUED for ever; a count of the
            // runs in each would tell too, but is past what GitHub answers on a busy repo.
            own_check = cut_short(*suites) ||
                        std::ranges::any_of(nodes_of(at_or_null(r, "commit"), "checkSuites"),
                                            [&](const auto& s) {
                                                return str_at(s, {"app", "slug"}) == login &&
                                                       (str_at(s, {"status"}) != "QUEUED" ||
                                                        !str_at(s, {"conclusion"}).empty());
                                            });
        }
        if (const auto* statuses = at(r, {"commit", "status", "contexts"});
            statuses != nullptr && statuses->is_array()) {
            own_check = own_check || std::ranges::any_of(statuses->as_array(), [&](const auto& s) {
                            return bot_login(s, "creator") == login;
                        });
        }
        out.push_back({.login = std::move(login),
                       .oid = str_at(r, {"commit", "oid"}),
                       .own_check = own_check});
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

// A job of a workflow is CI, also where a bot reviews as that app (github-actions).
bool is_reviewers_own(const PrFacts& f, const Check& c) {
    return c.run_id == 0 && !c.app.empty() &&
           std::ranges::contains(f.reviewers, c.app, &Reviewer::login);
}

// The expected reviews missing on this head, every one named, or nothing.
std::optional<Decision>
missing_reviews(const PrFacts& f, std::optional<TimePoint> head_since, TimePoint now) {
    // Some bots start only once CI is green, so the wait runs from the last check, not the push,
    // and never from before the PR existed. GitHub's times, not when lol first saw the head: a new
    // session must not start the wait over.
    std::optional<TimePoint> since;
    for (const auto& c : f.checks) {
        if (!is_reviewers_own(f, c)) {
            since = std::max(since, c.completed ? c.completed : c.started);
        }
    }
    since = since ? std::max(since, f.opened) : head_since;
    const auto waited = since ? now - *since : TimePoint::duration::zero();
    auto left = TimePoint::duration::zero();
    std::string details;
    std::vector<std::string> missing;
    for (const auto& r : f.reviewers) {
        const auto* own = own_check(f, r.login);
        const bool running = own != nullptr && own->state == CheckState::pending;
        const TimePoint::duration limit = running ? kSlowReviewStall : kNoReviewStall;
        const bool may_come =
            waited < limit && (running || (r.refused.empty() && !r.absent && !r.reviewed_head));
        // "Review rate limited" also comes as a green check, so that alone is no review.
        const bool passed = own != nullptr && own->conclusion == "SUCCESS" && r.refused.empty();
        if (passed || (r.reviewed_head && !may_come)) {
            continue;
        }
        std::string state = "it has not started on this head";
        if (running) {
            state = "its check is still running";
        } else if (!r.refused.empty()) {
            state = std::format("it said: \"{}\"", r.refused);
        } else if (r.absent) {
            state = "it did not come for an earlier head either";
        } else if (own != nullptr) {
            state =
                std::format("its check ended {} without a review of this head", own->conclusion);
        }
        if (may_come) {
            left = std::max(left, limit - waited);
        }
        missing.push_back(r.login);
        details += std::format("{}{}: {} (expected because {})",
                               details.empty() ? "" : "; ",
                               r.login,
                               state,
                               r.evidence);
    }
    if (missing.empty()) {
        return std::nullopt;
    }
    std::string names;
    for (const auto& login : missing) {
        names += (names.empty() ? "" : ", ") + login;
    }
    if (left == TimePoint::duration::zero()) {
        return Decision{
            .verdict = Verdict::unreviewed,
            .reason = std::format(
                "all else is green, but {} will not review this head. {}. Don't wait or stop: have "
                "a `review` agent review the diff against the request, fix what matters, then "
                "pr_write {{action: \"merge\", reviewed: \"<full sha of the reviewed head>\"}}, "
                "and say in the report that lol reviewed it itself",
                names,
                details),
            .missing_reviews = names,
            .missing = std::move(missing)};
    }
    return Decision{.verdict = Verdict::pending,
                    .reason = std::format("waiting for the review of {}, {} min left. {}",
                                          names,
                                          std::chrono::ceil<std::chrono::minutes>(left).count(),
                                          details),
                    .missing_reviews = names,
                    .missing = std::move(missing)};
}

// From kLastRound on: a reviewer that finds something new every time must not keep a run going.
std::string round_note(const PrFacts& f) {
    return f.review_rounds < kLastRound
               ? std::string()
               : std::format(". {} heads were reviewed already: fix only what breaks normal use, "
                             "answer and resolve the rest, and list it in the report",
                             f.review_rounds);
}

using ReviewOf = std::pair<std::string, std::string>; // bot, commit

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
        if (names_review(why)) { // not a deployment's "quota exceeded"
            f.spoke[login] = "it answered on this PR";
        }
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
    for (const auto& c : nodes_of(pr, "comments")) {
        const auto login = bot_login(c);
        const auto body = str_at(c, {"body"});
        const auto written = parse_time(str_at(c, {"updatedAt"}));
        // What a bot said about an earlier head says nothing about this one.
        const bool current = !written || !f.head_committed || *written >= *f.head_committed;
        if (login.empty()) {
            hear(c, body);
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
            if (current) {
                f.spoke[login] = "it says that its review is on the way";
            }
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

Reviewer reviewer(const PrFacts& f, std::string login, std::string evidence) {
    Reviewer r{.login = std::move(login),
               .evidence = std::move(evidence),
               .reviewed_head = std::ranges::contains(f.bots_on_head, r.login)};
    for (const auto& [bot, words] : f.refusals) {
        if (bot == r.login) {
            r.refused = words;
        }
    }
    return r;
}

} // namespace

Check check_from_json(const json::value& node) {
    Check c;
    if (str_at(node, {"__typename"}) == "StatusContext") {
        c.name = str_at(node, {"context"});
        c.conclusion = str_at(node, {"state"});
        c.state = status_context_state(c.conclusion);
        c.started = parse_time(str_at(node, {"createdAt"}));
        c.app = bot_login(node, "creator");
        c.title = str_at(node, {"description"});
        return c;
    }
    c.name = str_at(node, {"name"});
    c.app = str_at(node, {"checkSuite", "app", "slug"});
    c.title = str_at(node, {"title"});
    const auto status = str_at(node, {"status"});
    c.conclusion = str_at(node, {"conclusion"});
    c.state = check_run_state(status, c.conclusion);
    if (c.conclusion.empty()) {
        c.conclusion = status;
    }
    c.started = parse_time(str_at(node, {"startedAt"}));
    c.completed = parse_time(str_at(node, {"completedAt"}));
    if (const auto* steps = at(node, {"steps", "totalCount"});
        steps != nullptr && steps->is_int64()) {
        c.steps = static_cast<int>(steps->as_int64());
    }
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
    return c;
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
        return {.verdict = Verdict::unmergeable, .reason = "the PR is closed"};
    }
    for (const auto& c : f.checks) {
        for (const auto& a : c.annotations) {
            if (names_billing(a)) {
                return {.verdict = Verdict::billing,
                        .reason = std::format(
                            "{} names a billing/account lock: {}", c.name, a.substr(0, 160))};
            }
        }
    }
    if (f.mergeable == "CONFLICTING" || f.merge_state == "DIRTY") {
        return {.verdict = Verdict::unmergeable,
                .reason = "merge conflicts with the base branch: rebase and resolve"};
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
            running.push_back(&c); // a review still running is for missing_reviews()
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
                .reason = std::format("{} failed: {}", failed.size(), join_names(failed))};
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
                    .reason = std::format("pending for more than 2 h: {}", join_names(running))};
        }
        return {.verdict = Verdict::pending,
                .reason = std::format("{} running: {}", running.size(), join_names(running))};
    }
    if (f.checks.empty()) {
        if (head_since && now - *head_since > kNoChecksStall) {
            return {.verdict = Verdict::stalled, .reason = "no checks registered for 15 min"};
        }
        return {.verdict = Verdict::pending, .reason = "waiting for checks to register"};
    }
    if (f.mergeable == "UNKNOWN" || f.merge_state == "UNKNOWN") {
        return {.verdict = Verdict::pending, .reason = "GitHub is still computing mergeability"};
    }
    if (f.draft || f.merge_state == "DRAFT") {
        return {.verdict = Verdict::unmergeable, .reason = "draft PR: mark it ready (gh pr ready)"};
    }
    if (f.merge_state == "BEHIND") {
        return {.verdict = Verdict::unmergeable,
                .reason = "behind the base branch: gh pr update-branch, or rebase"};
    }
    if (f.unresolved_threads > 0) {
        return {.verdict = Verdict::threads,
                .reason = std::format(
                    "{} unresolved review thread(s){}", f.unresolved_threads, round_note(f))};
    }
    if (f.review_decision == "CHANGES_REQUESTED") {
        return {.verdict = Verdict::threads, .reason = "a reviewer requested changes"};
    }
    auto missing = f.checks_incomplete ? std::nullopt : missing_reviews(f, head_since, now);
    if (missing && missing->verdict == Verdict::pending) {
        return std::move(*missing); // it may also be the review GitHub requires
    }
    if (f.review_decision == "REVIEW_REQUIRED") {
        return {.verdict = Verdict::unmergeable,
                .reason = "GitHub requires a review that is missing (REVIEW_REQUIRED). Nothing lol "
                          "can do replaces it: don't try the merge again, report the block"};
    }
    if (f.merge_state == "BLOCKED") {
        return {.verdict = Verdict::unmergeable,
                .reason = "blocked by branch rules (required reviews or checks)"};
    }
    if (f.checks_incomplete) { // fetch_status pages every context; a rollup still cut short
        return {.verdict = Verdict::unmergeable,
                .reason = "the check list could not be read in full; no verdict from part of it"};
    }
    if (missing) {
        return std::move(*missing);
    }
    return {.verdict = Verdict::green,
            .reason = waiting.empty()
                          ? std::format("all {} checks passed; mergeable", f.checks.size())
                          : std::format("{} checks passed; mergeable. Not run, as it waits for an "
                                        "approval or a timer: {}. Say so in the report",
                                        f.checks.size() - waiting.size(),
                                        join_names(waiting))};
}

std::expected<PrFacts, std::string> facts_from_json(const json::value& pr) {
    if (!pr.is_object()) {
        return std::unexpected(std::string("no pull request in the response"));
    }
    PrFacts f;
    if (const auto* n = at(pr, {"number"}); n != nullptr && n->is_int64()) {
        f.number = n->as_int64();
    }
    f.url = str_at(pr, {"url"});
    f.state = str_at(pr, {"state"});
    f.head_sha = str_at(pr, {"headRefOid"});
    f.base_ref = str_at(pr, {"baseRefName"});
    if (const auto* q = at(pr, {"isMergeQueueEnabled"}); q != nullptr && q->is_bool()) {
        f.merge_queue = q->as_bool();
    }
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
    const auto* commits = at(pr, {"commits", "nodes"});
    if (commits != nullptr && commits->is_array() && !commits->as_array().empty()) {
        const auto& commit = commits->as_array().back();
        f.head_committed = parse_time(str_at(commit, {"commit", "committedDate"}));
        if (const auto* more =
                at(commit, {"commit", "statusCheckRollup", "contexts", "pageInfo", "hasNextPage"});
            more != nullptr && more->is_bool()) {
            f.checks_incomplete = more->as_bool();
        }
        f.checks_cursor =
            str_at(commit, {"commit", "statusCheckRollup", "contexts", "pageInfo", "endCursor"});
        const auto* contexts = at(commit, {"commit", "statusCheckRollup", "contexts", "nodes"});
        if (contexts != nullptr && contexts->is_array()) {
            for (const auto& node : contexts->as_array()) {
                f.checks.push_back(check_from_json(node));
            }
        }
    }
    if (f.number == 0 || f.head_sha.empty()) {
        return std::unexpected(std::string("the response has no PR number or head sha"));
    }
    if (!cut_short(at_or_null(pr, "files"))) {
        for (const auto& file : nodes_of(pr, "files")) {
            f.changed.push_back(str_at(file, {"path"}));
        }
    }
    if (cut_short(at_or_null(pr, "latestReviews"))) {
        f.reviewers.push_back(Reviewer{.login = std::string(kUnread),
                                       .evidence = "the list of reviewers was cut there"});
    }
    const auto no_reviews = read_words(pr, f);
    // A review counts as soon as it is there, even before the bot's check registers on the head.
    std::set<std::string> rounds;
    for (const std::string_view list : {"latestReviews", "reviews"}) {
        for (const auto& r : bot_reviews(pr, list)) {
            if (no_reviews.contains({r.login, r.oid})) {
                continue;
            }
            rounds.insert(r.oid);
            f.bots_here.push_back(r.login);
            if (r.oid == f.head_sha) {
                f.bots_on_head.push_back(r.login);
            }
        }
    }
    f.review_rounds = static_cast<int>(rounds.size());
    // Every review, not only each bot's latest: that one may be from before its check registered.
    for (const std::string_view list : {"latestReviews", "reviews"}) {
        for (auto& r : bot_reviews(pr, list)) {
            if (!r.own_check || std::ranges::contains(f.reviewers, r.login, &Reviewer::login)) {
                continue;
            }
            f.reviewers.push_back(reviewer(f, r.login, "it reviewed an earlier commit of this PR"));
        }
    }
    const auto expect = [&f](const std::string& login, std::string evidence) {
        if (!std::ranges::contains(f.bots_here, login) &&
            !std::ranges::contains(f.reviewers, login, &Reviewer::login)) {
            f.reviewers.push_back(reviewer(f, login, std::move(evidence)));
        }
    };
    // Not for a check's title alone: "Review skipped" is all that some apps ever leave.
    for (const auto& [login, said] : f.spoke) {
        expect(login, said);
    }
    return f;
}

std::vector<Commenter>
expect_usual_reviewers(PrFacts& facts, const json::value& merged, bool complete) {
    if (!merged.is_array()) {
        return {};
    }
    std::vector<std::pair<std::string, const json::value*>> prs; // ISO times sort as text
    for (const auto& pr : merged.as_array()) {
        prs.emplace_back(str_at(pr, {"mergedAt"}), &pr);
    }
    std::ranges::stable_sort(
        prs, std::ranges::greater{}, &std::pair<std::string, const json::value*>::first);
    if (complete) {
        prs.resize(std::min(prs.size(), kHistory));
    }

    // Who took part in each. In a list that was cut short any bot may be in the rest, so that PR
    // counts for every bot, and for one that was never read.
    struct Merged {
        std::int64_t number = 0;
        std::set<std::string> on_head; // reviewed the merged head
        std::set<std::string> any;     // reviewed some commit, or commented
        bool cut = false;
    };

    std::vector<Merged> seen;
    std::set<std::string> checking; // bots with a check of their own
    std::set<std::string> others;
    for (const auto& [merged_at, pr] : prs) {
        Merged m;
        m.number = int_at(*pr, {"number"});
        for (const auto& r : bot_reviews(*pr, "latestReviews")) {
            m.any.insert(r.login);
            if (r.oid == str_at(*pr, {"headRefOid"})) {
                m.on_head.insert(r.login);
            }
            (r.own_check ? checking : others).insert(r.login);
        }
        for (const auto& c : nodes_of(*pr, "comments")) {
            if (auto login = bot_login(c); !login.empty()) {
                others.insert(login);
                m.any.insert(std::move(login));
            }
        }
        m.cut = cut_short(at_or_null(*pr, "latestReviews"));
        seen.push_back(std::move(m));
    }
    for (const auto& r : facts.reviewers) {
        checking.insert(r.login); // seen with its check on this PR
    }

    const auto usual = [&](const std::string& login,
                           std::set<std::string> Merged::* took_part,
                           std::string_view did) -> std::optional<std::string> {
        const auto n = std::ranges::count_if(
            seen, [&](const Merged& m) { return (m.*took_part).contains(login); });
        const auto possible = std::ranges::count_if(
            seen, [&](const Merged& m) { return m.cut || (m.*took_part).contains(login); });
        if (possible * 2 <= std::ssize(seen) && (complete || n == 0)) {
            return std::nullopt;
        }
        return possible > n
                   ? std::format("it {} {} of {} merged PRs, and {} more had more reviewers than "
                                 "were read",
                                 did,
                                 n,
                                 prs.size(),
                                 possible - n)
               : complete ? std::format("it {} {} of the last {} merged PRs", did, n, prs.size())
                          : std::format("it {} {} of the {} merged PRs read, and the ones merged "
                                        "last may not be among them",
                                        did,
                                        n,
                                        prs.size());
    };
    checking.insert(std::string(kUnread));
    for (const auto& login : checking) {
        auto why = usual(login, &Merged::on_head, "reviewed");
        if (why && !std::ranges::contains(facts.reviewers, login, &Reviewer::login)) {
            facts.reviewers.push_back(reviewer(facts, login, std::move(*why)));
        }
    }
    std::vector<Commenter> maybe;
    for (const auto& login : others) { // many of these review only when the PR opens
        if (checking.contains(login) || std::ranges::contains(facts.bots_here, login)) {
            continue;
        }
        const auto last =
            std::ranges::find_if(seen, [&login](const Merged& m) { return m.any.contains(login); });
        if (auto why = usual(login, &Merged::any, "reviewed"); why && last != seen.end()) {
            maybe.push_back({.login = login, .pr = last->number, .evidence = std::move(*why)});
        }
    }
    return maybe;
}

void expect_commenter(PrFacts& facts, const Commenter& bot) {
    facts.reviewers.push_back(reviewer(facts, bot.login, bot.evidence));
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
                mark = "-";
                break;
            case CheckState::pending:
                break;
            }
            out += std::format("  {} {} · {}", mark, c.name, lower(c.conclusion));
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
