#include "lol/tools/forge/verdict.hpp"

#include "lol/tools/forge/gh.hpp"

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

// The login of a review's author when it is a bot, else empty. It equals the app's slug in GraphQL;
// REST adds "[bot]", stripped here so that neither form is ever missed.
std::string bot_login(const json::value& review) {
    if (str_at(review, {"author", "__typename"}) != "Bot") {
        return {};
    }
    auto login = str_at(review, {"author", "login"});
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

// GitHub holds more of this list than the response does.
bool cut_short(const json::value& list) {
    const auto* more = at(list, {"pageInfo", "hasNextPage"});
    return more != nullptr && more->is_bool() && more->as_bool();
}

// The reviews in `list` (latestReviews or reviews) of a PR by bots whose app posted a check of its
// own on the reviewed commit, or may have: its check suites were not all read.
std::vector<BotReview> bot_reviews(const json::value& pr, std::string_view list) {
    std::vector<BotReview> out;
    const auto* reviews = at(pr, {list, "nodes"});
    if (reviews == nullptr || !reviews->is_array()) {
        return out;
    }
    for (const auto& r : reviews->as_array()) {
        auto login = bot_login(r);
        const auto* suites = at(r, {"commit", "checkSuites", "nodes"});
        if (login.empty() || suites == nullptr || !suites->is_array()) {
            continue;
        }
        // GitHub opens an empty suite for every installed app: only one with runs counts.
        const bool own_check = std::ranges::any_of(suites->as_array(), [&](const auto& s) {
            return str_at(s, {"app", "slug"}) == login &&
                   int_at(s, {"checkRuns", "totalCount"}) > 0;
        });
        if (own_check || cut_short(*at(r, {"commit", "checkSuites"}))) {
            out.push_back({.login = std::move(login), .oid = str_at(r, {"commit", "oid"})});
        }
    }
    return out;
}

// The expected reviews missing on this head, every one named, or nothing. All else is green.
std::optional<Decision>
missing_reviews(const PrFacts& f, std::optional<TimePoint> head_since, TimePoint now) {
    std::string names;
    std::string details;
    for (const auto& r : f.reviewers) {
        const Check* own = nullptr;
        for (const auto& c : f.checks) {
            if (c.app == r.login && (own == nullptr || c.conclusion == "SUCCESS")) {
                own = &c;
            }
        }
        if (r.reviewed_head || (own != nullptr && own->conclusion == "SUCCESS")) {
            continue;
        }
        names += (names.empty() ? "" : ", ") + r.login;
        details += std::format(
            "{}{}: {} (expected because {})",
            details.empty() ? "" : "; ",
            r.login,
            own == nullptr
                ? std::string("it has not started on this head")
                : std::format("its check ended {} without a review of this head", own->conclusion),
            r.evidence);
    }
    if (names.empty()) {
        return std::nullopt;
    }
    // Some bots start only once CI is green, so the wait runs from the last check, not the push,
    // and never from before the PR existed. GitHub's times, not when lol first saw the head: a new
    // session must not start the wait over.
    std::optional<TimePoint> since;
    for (const auto& c : f.checks) {
        since = std::max(since, c.completed ? c.completed : c.started);
    }
    since = since ? std::max(since, f.opened) : head_since;
    const auto waited = since ? now - *since : TimePoint::duration::zero();
    if (waited >= kNoReviewStall) {
        return Decision{.verdict = Verdict::stalled,
                        .reason = std::format(
                            "no review from {} 15 min after the checks finished. {}. Re-request "
                            "it, or report it: the user can ask to merge without it",
                            names,
                            details),
                        .missing_reviews = names};
    }
    const auto left = std::chrono::ceil<std::chrono::minutes>(kNoReviewStall - waited).count();
    return Decision{.verdict = Verdict::pending,
                    .reason = std::format(
                        "waiting for the review of {}, {} min left. {}", names, left, details),
                    .missing_reviews = names};
}

} // namespace

Check check_from_json(const json::value& node) {
    Check c;
    if (str_at(node, {"__typename"}) == "StatusContext") {
        c.name = str_at(node, {"context"});
        c.conclusion = str_at(node, {"state"});
        c.state = status_context_state(c.conclusion);
        c.started = parse_time(str_at(node, {"createdAt"}));
        return c;
    }
    c.name = str_at(node, {"name"});
    c.app = str_at(node, {"checkSuite", "app", "slug"});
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
    for (const auto& c : f.checks) {
        if (c.state == CheckState::failure) {
            failed.push_back(&c);
        } else if (c.state == CheckState::pending) {
            running.push_back(&c);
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
                .reason = std::format("{} unresolved review thread(s)", f.unresolved_threads)};
    }
    if (f.review_decision == "CHANGES_REQUESTED") {
        return {.verdict = Verdict::threads, .reason = "a reviewer requested changes"};
    }
    if (f.review_decision == "REVIEW_REQUIRED") {
        return {.verdict = Verdict::unmergeable,
                .reason = "a required review is missing (reviewDecision REVIEW_REQUIRED)"};
    }
    if (f.merge_state == "BLOCKED") {
        return {.verdict = Verdict::unmergeable,
                .reason = "blocked by branch rules (required reviews or checks)"};
    }
    if (f.checks_incomplete) { // fetch_status pages every context; a rollup still cut short
        return {.verdict = Verdict::unmergeable,
                .reason = "the check list could not be read in full; no verdict from part of it"};
    }
    if (auto missing = missing_reviews(f, head_since, now)) {
        return std::move(*missing);
    }
    return {.verdict = Verdict::green,
            .reason = std::format("all {} checks passed; mergeable", f.checks.size())};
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
    if (const auto* reviews = at(pr, {"latestReviews"});
        reviews != nullptr && cut_short(*reviews)) {
        f.reviewers.push_back(Reviewer{.login = std::string(kUnread),
                                       .evidence = "the list of reviewers was cut there"});
    }
    // A review counts as soon as it is there, even before the bot's check registers on the head.
    if (const auto* reviews = at(pr, {"latestReviews", "nodes"});
        reviews != nullptr && reviews->is_array()) {
        for (const auto& r : reviews->as_array()) {
            if (auto login = bot_login(r);
                !login.empty() && str_at(r, {"commit", "oid"}) == f.head_sha) {
                f.bots_on_head.push_back(std::move(login));
            }
        }
    }
    // Every review, not only each bot's latest: that one may be from before its check registered.
    for (const std::string_view list : {"latestReviews", "reviews"}) {
        for (auto& r : bot_reviews(pr, list)) {
            if (std::ranges::contains(f.reviewers, r.login, &Reviewer::login)) {
                continue;
            }
            const bool head = std::ranges::contains(f.bots_on_head, r.login);
            f.reviewers.push_back(Reviewer{.login = std::move(r.login),
                                           .evidence = "it reviewed an earlier commit of this PR",
                                           .reviewed_head = head});
        }
    }
    return f;
}

void expect_usual_reviewers(PrFacts& facts, const json::value& merged, bool complete) {
    if (!merged.is_array()) {
        return;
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

    // Who reviewed each head. In a list that was cut short any bot may be in the rest, so that PR
    // counts for every bot, and for one that was never read.
    struct Merged {
        std::set<std::string> bots;
        bool cut = false;
    };

    std::vector<Merged> seen;
    std::set<std::string> logins{std::string(kUnread)};
    for (const auto& [merged_at, pr] : prs) {
        Merged m;
        for (const auto& r : bot_reviews(*pr, "latestReviews")) {
            if (r.oid == str_at(*pr, {"headRefOid"})) {
                m.bots.insert(r.login);
                logins.insert(r.login);
            }
        }
        const auto* reviews = at(*pr, {"latestReviews"});
        m.cut = reviews != nullptr && cut_short(*reviews);
        seen.push_back(std::move(m));
    }
    for (const auto& login : logins) {
        const auto n = std::ranges::count_if(
            seen, [&login](const Merged& m) { return m.bots.contains(login); });
        const auto possible = std::ranges::count_if(
            seen, [&login](const Merged& m) { return m.cut || m.bots.contains(login); });
        if ((possible * 2 > std::ssize(seen) || (!complete && n > 0)) &&
            !std::ranges::contains(facts.reviewers, login, &Reviewer::login)) {
            facts.reviewers.push_back(Reviewer{
                .login = login,
                .evidence =
                    possible > n
                        ? std::format("it reviewed {} of {} merged PRs, and {} more had more "
                                      "reviewers than were read",
                                      n,
                                      prs.size(),
                                      possible - n)
                    : complete
                        ? std::format("it reviewed {} of the last {} merged PRs", n, prs.size())
                        : std::format("it reviewed {} of the {} merged PRs read, and the "
                                      "ones merged last may not be among them",
                                      n,
                                      prs.size()),
                .reviewed_head = std::ranges::contains(facts.bots_on_head, login)});
        }
    }
}

std::string waiver(const PrFacts& f, const Decision& d) {
    return d.verdict == Verdict::stalled && !d.missing_reviews.empty()
               ? std::format("#{} {} {}", f.number, f.head_sha, d.missing_reviews)
               : std::string();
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
    if (const auto w = waiver(f, d); !w.empty()) {
        out += "\nwaiver: " + w;
    }
    return out;
}

} // namespace lol::tools::forge
