#include "lol/tools/forge/gh.hpp"

#include "lol/config/scrub.hpp"
#include "lol/tools/forge/body_file.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/result.hpp"

#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/parse.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <iterator>
#include <system_error>
#include <utility>

namespace lol::tools::forge {

namespace asio = boost::asio;
namespace json = boost::json;

namespace {

constexpr std::size_t kMaxOut = 32UZ * 1024 * 1024;
constexpr std::size_t kExcerpt = 200;

std::string trimmed(std::string_view s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
        s.remove_suffix(1);
    }
    while (!s.empty() && (s.front() == '\n' || s.front() == ' ')) {
        s.remove_prefix(1);
    }
    return std::string(s);
}

bool at_work(const WaitHandle& h) {
    return !h.done && !h.stop;
}

} // namespace

ForgeState::~ForgeState() {
    stop_waits();
}

std::chrono::system_clock::time_point ForgeState::first_seen(std::int64_t pr,
                                                             const std::string& sha) {
    const auto t = now(); // outside the lock: an injected clock may do anything
    const std::scoped_lock lock(mutex_);
    return seen_.try_emplace(std::pair{pr, sha}, t).first->second;
}

std::optional<std::chrono::system_clock::time_point>
ForgeState::unknown_since(std::int64_t pr, const std::string& sha, bool unknown) {
    constexpr auto kGap = std::chrono::minutes(15); // it may have been known in between
    const auto t = now();
    const std::scoped_lock lock(mutex_);
    const std::pair key{pr, sha};
    if (!unknown) {
        unknown_.erase(key);
        return std::nullopt;
    }
    auto& seen = unknown_.try_emplace(key, Unknown{.since = t, .last = t}).first->second;
    if (t - seen.last > kGap) {
        seen.since = t;
    }
    seen.last = t;
    return seen.since;
}

bool ForgeState::claim_rerun(std::int64_t run, std::string jobs, std::set<std::int64_t> ids) {
    const std::scoped_lock lock(mutex_);
    return reran_
        .try_emplace(run, Rerun{.at = now(), .jobs = std::move(jobs), .ids = std::move(ids)})
        .second;
}

std::optional<ForgeState::Rerun> ForgeState::rerun_of(std::int64_t run) const {
    const std::scoped_lock lock(mutex_);
    const auto it = reran_.find(run);
    return it == reran_.end() ? std::nullopt : std::optional{it->second};
}

void ForgeState::release_rerun(std::int64_t run) {
    const std::scoped_lock lock(mutex_);
    reran_.erase(run);
}

void ForgeState::note_judged(std::int64_t job, Blame blame) {
    const std::scoped_lock lock(mutex_);
    judged_.emplace(job, blame);
}

std::optional<Blame> ForgeState::judged(std::int64_t job) const {
    const std::scoped_lock lock(mutex_);
    const auto it = judged_.find(job);
    return it == judged_.end() ? std::nullopt : std::optional{it->second};
}

bool ForgeState::note_told(const std::string& what, const std::string& updated) {
    const std::scoped_lock lock(mutex_);
    const auto [it, first] = told_.try_emplace(what, updated);
    return first || std::exchange(it->second, updated) != updated;
}

bool ForgeState::told(const std::string& what, const std::string& updated) const {
    const std::scoped_lock lock(mutex_);
    const auto it = told_.find(what);
    return it != told_.end() && it->second == updated;
}

std::size_t ForgeState::note_red(const std::string& pr_url, const std::string& sha) {
    const std::scoped_lock lock(mutex_);
    auto& heads = red_[pr_url];
    heads.insert(sha);
    return heads.size();
}

void ForgeState::note_passed(const std::string& pr_url) {
    const std::scoped_lock lock(mutex_);
    red_.erase(pr_url);
}

void ForgeState::note_conversation(const std::string& pr_url, Conversation comments) {
    const std::scoped_lock lock(mutex_);
    conversations_.insert_or_assign(pr_url, std::move(comments));
}

Conversation ForgeState::conversation(const std::string& pr_url) const {
    const std::scoped_lock lock(mutex_);
    const auto it = conversations_.find(pr_url);
    return it == conversations_.end() ? Conversation{} : it->second;
}

void ForgeState::note_receipt(std::int64_t pr, std::string text) {
    const std::scoped_lock lock(mutex_);
    receipts_.insert_or_assign(pr, std::move(text));
}

std::optional<std::string> ForgeState::receipt(std::int64_t pr) const {
    const std::scoped_lock lock(mutex_);
    const auto it = receipts_.find(pr);
    return it == receipts_.end() ? std::nullopt : std::optional{it->second};
}

void ForgeState::note_repo(const std::filesystem::path& cwd, RepoInfo info) {
    const std::scoped_lock lock(mutex_);
    repos_.insert_or_assign(cwd, std::move(info));
}

std::optional<RepoInfo> ForgeState::repo(const std::filesystem::path& cwd) const {
    const std::scoped_lock lock(mutex_);
    const auto it = repos_.find(cwd);
    return it == repos_.end() ? std::nullopt : std::optional{it->second};
}

std::shared_ptr<WaitHandle> ForgeState::add_wait(std::string id) {
    auto h = std::make_shared<WaitHandle>();
    h->id = std::move(id);
    const std::scoped_lock lock(mutex_);
    std::erase_if(waits_, [](const auto& w) { return w->done.load(); });
    waits_.push_back(h);
    return h;
}

void ForgeState::note_merging(const std::string& pr_url) {
    const std::scoped_lock lock(mutex_);
    merging_.insert(pr_url);
}

bool ForgeState::merging(const std::string& pr_url) const {
    const std::scoped_lock lock(mutex_);
    return merging_.contains(pr_url);
}

std::shared_ptr<MergeWatch>
ForgeState::add_watch(std::string base, Landing landing, std::shared_ptr<void> held) {
    landing.seen = now();
    auto watch = std::make_shared<MergeWatch>();
    watch->base = std::move(base);
    watch->sha = landing.sha;
    std::vector<std::shared_ptr<MergeWatch>> taken_over; // they let go outside the lock
    {
        const std::scoped_lock lock(mutex_);
        auto& there = landings_[watch->base];
        if (std::ranges::contains(there, landing.sha, &Landing::sha)) {
            return nullptr;
        }
        std::erase_if(watches_, [](const auto& w) { return w->done.load(); });
        const auto after = std::ranges::upper_bound(there, landing.merged, {}, &Landing::merged);
        const bool newest = after == there.end();
        there.insert(after, std::move(landing));
        if (newest) {
            std::ranges::copy_if(watches_, std::back_inserter(taken_over), [&](const auto& w) {
                return w->base == watch->base;
            });
            watch->hold(std::move(held));
        }
        const auto live = [](const auto& w) { return !w->stop && !w->outdone; };
        if (std::ranges::count_if(watches_, live) >= kMostWatches) {
            const auto oldest = *std::ranges::find_if(watches_, live);
            oldest->outdone = true;
            taken_over.push_back(oldest);
        }
        watches_.push_back(watch);
    }
    for (const auto& w : taken_over) {
        w->let_go();
    }
    return watch;
}

std::vector<ForgeState::Landing> ForgeState::newer_than(const MergeWatch& watch) const {
    const std::scoped_lock lock(mutex_);
    const auto& there = landings_.at(watch.base);
    const auto own = std::ranges::find(there, watch.sha, &Landing::sha);
    return {std::next(own), there.end()};
}

std::shared_ptr<ReviewWatch> ForgeState::add_review(const std::string& pr_url, bool of_project) {
    auto watch = std::make_shared<ReviewWatch>();
    watch->of_project = of_project;
    const std::scoped_lock lock(mutex_);
    std::erase_if(reviews_, [](const auto& r) { return !at_work(*r.second); });
    if (reviews_.contains(pr_url) || reviews_.size() >= kMostReviews) {
        return nullptr;
    }
    return reviews_.emplace(pr_url, std::move(watch)).first->second;
}

std::vector<std::string> ForgeState::in_review() const {
    std::vector<std::string> out;
    const std::scoped_lock lock(mutex_);
    for (const auto& [url, watch] : reviews_) {
        if (at_work(*watch)) {
            out.push_back(url);
        }
    }
    return out;
}

void ForgeState::end_review(const std::string& pr_url) {
    const std::scoped_lock lock(mutex_);
    if (const auto it = reviews_.find(pr_url); it != reviews_.end()) {
        it->second->stop = true;
    }
}

ReviewsKept ForgeState::reviews_kept() const {
    ReviewsKept out;
    const std::scoped_lock lock(mutex_);
    for (const auto& [url, watch] : reviews_) {
        if (watch->of_project && at_work(*watch)) {
            out.prs.push_back(url);
        }
    }
    if (!out.prs.empty()) {
        // GitHub's ids alone: a verdict, or what is not pushed, is looked at anew.
        std::ranges::copy_if(told_, std::back_inserter(out.told), [](const auto& told) {
            return !told.first.contains(' ');
        });
    }
    return out;
}

std::size_t ForgeState::live_waits() const {
    const auto live = [](const auto& w) { return !w->done.load(); };
    const std::scoped_lock lock(mutex_);
    return static_cast<std::size_t>(
        std::ranges::count_if(waits_, live) + std::ranges::count_if(watches_, live) +
        std::ranges::count_if(reviews_, [&](const auto& r) { return live(r.second); }));
}

void ForgeState::stop_waits() noexcept {
    const std::scoped_lock lock(mutex_);
    for (const auto& w : waits_) {
        w->stop = true;
    }
    for (const auto& w : watches_) {
        w->stop = true;
    }
    for (const auto& [url, watch] : reviews_) {
        watch->stop = true;
    }
}

std::vector<std::string> kept_from_gh(std::vector<std::string> secret_names) {
    std::erase_if(secret_names, [](const std::string& name) {
        return name == "GH_TOKEN" || name == "GITHUB_TOKEN";
    });
    return secret_names;
}

ProcessGhRunner::ProcessGhRunner(std::filesystem::path scratch_dir,
                                 std::function<std::vector<std::string>()> secret_env,
                                 std::chrono::milliseconds deadline,
                                 SpawnHooks hooks)
    : scratch_dir_(std::move(scratch_dir))
    , secret_env_(std::move(secret_env))
    , deadline_(deadline)
    , hooks_(std::move(hooks)) {
}

ProcessGhRunner::~ProcessGhRunner() {
    state().stop_waits(); // before this object is gone, not after (base dtor runs later)
}

asio::awaitable<std::expected<GhOutput, std::string>> ProcessGhRunner::run(
    std::vector<std::string> args, std::string_view stdin_data, const std::filesystem::path& cwd) {
    std::optional<BodyFile> body;
    if (!stdin_data.empty()) {
        auto file = BodyFile::write(scratch_dir_, stdin_data);
        if (!file) {
            co_return std::unexpected(file.error());
        }
        body.emplace(std::move(*file));
        args.emplace_back("--input");
        args.push_back(body->path().string());
    }
    const auto label = describe(args);
    ChildEnv env;
    if (secret_env_) {
        env.strip = kept_from_gh(secret_env_());
    }
    // With either of them gh writes into a pipe as to a terminal: its JSON is coloured, and no
    // answer parses.
    env.strip.insert(env.strip.end(), {"CLICOLOR_FORCE", "GH_FORCE_TTY"});
    SpawnSpec spec{.argv = {"gh"}, .cwd = cwd, .env = child_environment(env), .hooks = hooks_};
    spec.argv.insert(spec.argv.end(), args.begin(), args.end());
    auto r = co_await run_command(std::move(spec), known(), kMaxOut, deadline_);
    if (!r) {
        co_return std::unexpected(r.error());
    }
    if (r->truncated) {
        // A prefix passed off as the whole (a job log, a JSON page) misleads: say it was cut.
        co_return std::unexpected(
            std::format("{}: output passed {} MiB and was cut; open it with gh directly",
                        label,
                        kMaxOut >> 20));
    }
    co_return GhOutput{
        .exit_code = r->exit_code, .out = std::move(r->out), .err = std::move(r->err)};
}

std::string describe(const std::vector<std::string>& args) {
    std::string out = "gh";
    std::size_t words = 0;
    for (const auto& a : args) {
        if (words++ == 3 || a.size() > 40 || a.find('\n') != std::string::npos) {
            break;
        }
        out += ' ';
        out += a;
    }
    return out;
}

namespace {

// Why gh failed: a line of it may be all that is told.
Failed failed(std::string_view label, GhOutput ran, const config::Scrubber* known) {
    constexpr std::size_t kLastWords = 600;
    auto said = ran.err.shown().empty() ? config::Said(std::move(ran.out), kLastWords, known)
                                        : std::move(ran.err);
    auto why = std::format("{}: exit {}: {}",
                           label,
                           ran.exit_code,
                           trimmed(config::last_marked(said.shown(), kLastWords)));
    return Failed{.why = std::move(why), .said = std::move(said)};
}

std::expected<std::string, Failed> text_of(std::string_view label,
                                           std::expected<GhOutput, std::string> r,
                                           const config::Scrubber* known) {
    if (!r) {
        return std::unexpected(Failed{.why = std::format("{}: {}", label, r.error())});
    }
    if (r->exit_code != 0) {
        return std::unexpected(failed(label, std::move(*r), known));
    }
    return std::move(r->out);
}

bool in_range(char c, unsigned char from, unsigned char to) {
    const auto u = static_cast<unsigned char>(c);
    return u >= from && u <= to;
}

// How many bytes the UTF-8 character at `at` has; 0 when it is none.
std::size_t character_length(std::string_view s, std::size_t at) {
    const char lead = s[at];
    const std::size_t length = in_range(lead, 0, 0x7f)      ? 1
                               : in_range(lead, 0xc2, 0xdf) ? 2
                               : in_range(lead, 0xe0, 0xef) ? 3
                               : in_range(lead, 0xf0, 0xf4) ? 4
                                                            : 0;
    const auto rest = s.substr(at).substr(0, length);
    // Written longer than needed, a surrogate, or past the last character: the second byte tells.
    if (rest.size() > 1 && ((lead == '\xe0' && in_range(rest[1], 0x80, 0x9f)) ||
                            (lead == '\xed' && in_range(rest[1], 0xa0, 0xbf)) ||
                            (lead == '\xf0' && in_range(rest[1], 0x80, 0x8f)) ||
                            (lead == '\xf4' && in_range(rest[1], 0x90, 0xbf)))) {
        return 0;
    }
    return rest.size() == length &&
                   std::ranges::all_of(rest.substr(std::min<std::size_t>(1, length)),
                                       [](char c) { return in_range(c, 0x80, 0xbf); })
               ? length
               : 0;
}

// A control character past ASCII, as UTF-8 writes it: U+0080 to U+009F.
bool is_c1(std::string_view s, std::size_t at) {
    return s[at] == '\xc2' && at + 1 < s.size() && in_range(s[at + 1], 0x80, 0x9f);
}

// The length of the escape sequence at `at`, which is ESC or an 8-bit form of `ESC x`.
std::size_t escape_length(std::string_view s, std::size_t at) {
    if (at + 1 == s.size()) {
        return 1;
    }
    const char kind = s[at] == '\x1b' ? s[at + 1] : static_cast<char>(s[at + 1] - 0x40);
    auto end = at + 2;
    const auto skip = [&](unsigned char from, unsigned char to) {
        while (end < s.size() && in_range(s[end], from, to)) {
            ++end;
        }
    };
    if (kind == '[') { // colours, cursor: parameters, then one final byte
        skip(0x20, 0x3f);
        return end - at + (end < s.size() && in_range(s[end], 0x40, 0x7e) ? 1 : 0);
    }
    if (std::string_view{"]PX^_"}.contains(kind)) { // a title, link or clipboard up to its end
        for (; end < s.size() && s[end] != '\n' && s[end] != '\r'; ++end) {
            if (s[end] == '\a') {
                return end + 1 - at;
            }
            if (s.substr(end).starts_with("\x1b\\") || s.substr(end).starts_with("\xc2\x9c")) {
                return end + 2 - at;
            }
            if (s[end] == '\x1b') {
                break; // never closed: the next sequence begins
            }
        }
        return end - at;
    }
    if (in_range(kind, 0x20, 0x2f)) { // a character set
        skip(0x20, 0x2f);
        return end - at + (end < s.size() && in_range(s[end], 0x30, 0x7e) ? 1 : 0);
    }
    return s[at] != '\x1b' || in_range(kind, 0x30, 0x7e) ? 2 : 1;
}

} // namespace

std::string plain_text(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size();) {
        if (raw[i] == '\x1b' || is_c1(raw, i)) {
            i += escape_length(raw, i);
            continue;
        }
        const auto length = character_length(raw, i);
        const char c = raw[i];
        if (length > 1) {
            out += raw.substr(i, length);
        } else if (c == '\r') {
            out += raw.substr(i + 1).starts_with('\n') ? "" : "\n"; // a redrawn line
        } else if (c == '\n' || c == '\t' ||
                   // Not the controls, nor those of an 8-bit terminal outside any character.
                   !(in_range(c, 0, 0x1f) || in_range(c, 0x7f, 0x9f))) {
            out += c;
        }
        i += std::max<std::size_t>(length, 1);
    }
    return out;
}

namespace {

// GitHub answered at least part of a GraphQL call.
bool holds_data(std::string_view out) {
    boost::system::error_code ec;
    const auto v = json::parse(out, ec);
    const auto* data = ec ? nullptr : at(v, {"data"});
    return data != nullptr && data->is_object() &&
           std::ranges::any_of(data->as_object(),
                               [](const auto& field) { return !field.value().is_null(); });
}

} // namespace

std::optional<RateLimit> rate_limited(const GhOutput& out) {
    if (out.exit_code == 0) {
        return std::nullopt;
    }
    std::string text = out.out;
    std::ranges::transform(text, text.begin(), [](char c) {
        return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    });
    const auto err = out.err.lower();
    const auto says = [&err, &text](std::string_view s) {
        return err.contains(s) || text.contains(s);
    };
    constexpr std::array<std::string_view, 5> kSigns{"secondary rate limit",
                                                     "rate limit exceeded",
                                                     "http 429",
                                                     "abuse detection",
                                                     "too many requests"};
    // "API rate limit already exceeded for user ID …" names both words apart.
    const bool exceeded = says("rate limit") && says("exceeded");
    if (!exceeded && std::ranges::none_of(kSigns, says)) {
        return std::nullopt;
    }
    // What a mutation did before the limit it would do again, and a comment may quote a limit.
    if (holds_data(out.out)) {
        return std::nullopt;
    }
    RateLimit limit;
    constexpr std::string_view kHeader = "retry-after:";
    const auto told = err.number_behind(kHeader);
    const auto seconds = (told ? told : config::number_behind(text, kHeader)).value_or(0);
    if (seconds > 0) {
        constexpr std::int64_t kMostSeconds = std::int64_t{15} * 60; // more is a broken header
        limit.retry_after = std::chrono::seconds(std::min(seconds, kMostSeconds));
    }
    return limit;
}

namespace {

asio::awaitable<void> pause(ForgeState& state, std::chrono::milliseconds d) {
    if (state.sleep) {
        co_await state.sleep(d);
        co_return;
    }
    asio::steady_timer timer(co_await asio::this_coro::executor, d);
    co_await timer.async_wait(asio::use_awaitable); // cancelled with the call
}

// gh.run, waiting out GitHub's rate limits (bounded: ForgeState::rate_retries).
asio::awaitable<std::expected<GhOutput, std::string>>
run_paced(GhRunner& gh, const std::vector<std::string>& args, const std::filesystem::path& cwd) {
    auto& state = gh.state();
    for (int tried = 0;; ++tried) {
        auto r = co_await gh.run(args, {}, cwd);
        const auto limit = r ? rate_limited(*r) : std::nullopt;
        if (!limit || tried >= state.rate_retries) {
            if (limit) {
                r->err.add(std::format("\n(GitHub's rate limit held through {} waits; try again "
                                       "in a few minutes)",
                                       tried));
            }
            co_return r;
        }
        auto wait = limit->retry_after;
        if (wait.count() == 0) {
            wait = state.rate_backoff * (1LL << tried);
            // Jitter, so parallel agents that hit the limit together do not return together.
            const auto spread = std::chrono::steady_clock::now().time_since_epoch().count();
            wait +=
                wait * (static_cast<std::int64_t>(static_cast<std::uint64_t>(spread) % 200)) / 1000;
        }
        co_await pause(state, wait);
    }
}

} // namespace

std::expected<void, std::string> refuse_partial(const json::value& response) {
    if (const auto* errors = at(response, {"errors"});
        errors != nullptr && errors->is_array() && !errors->as_array().empty()) {
        return std::unexpected(
            std::format("GitHub returned partial data ({}): nothing follows from it, try again",
                        str_at(errors->as_array().front(), {"message"})));
    }
    return {};
}

asio::awaitable<std::expected<std::string, Failed>>
run_text(GhRunner& gh, std::vector<std::string> args, const std::filesystem::path& cwd) {
    const auto label = describe(args);
    auto r = co_await run_paced(gh, args, cwd);
    co_return text_of(label, std::move(r), gh.known());
}

asio::awaitable<std::expected<std::string, std::string>>
run_raw(GhRunner& gh, std::string path, const std::filesystem::path& cwd) {
    // gh refuses a raw body with escape sequences since 2.97.0, and every Actions log has some.
    std::vector<std::string> args{"api", path, "--allow-escape-sequences"};
    const auto label = describe(args);
    auto r = co_await run_paced(gh, args, cwd);
    if (r && r->exit_code != 0 &&
        r->err.contains("unknown flag: --allow-escape-sequences")) { // an older gh prints it as is
        std::vector<std::string> plain{"api", std::move(path)};
        r = co_await run_paced(gh, plain, cwd);
    }
    co_return text_of(label, std::move(r), gh.known())
        .transform([](const std::string& s) { return plain_text(s); })
        .transform_error([](const Failed& f) { return f.why; });
}

asio::awaitable<std::expected<json::value, std::string>>
run_json(GhRunner& gh, std::vector<std::string> args, const std::filesystem::path& cwd) {
    const auto label = describe(args);
    auto r = co_await run_paced(gh, args, cwd);
    if (!r) {
        co_return std::unexpected(std::format("{}: {}", label, r.error()));
    }
    boost::system::error_code ec;
    auto v = json::parse(r->out, ec);
    if (r->exit_code != 0) {
        // GraphQL errors still print the response; keep data when there is some.
        if (!ec && v.is_object() && v.as_object().contains("data") &&
            !v.as_object().at("data").is_null()) {
            co_return v;
        }
        co_return std::unexpected(failed(label, std::move(*r), gh.known()).why);
    }
    if (ec) {
        co_return std::unexpected(
            std::format("{}: expected JSON, got: {}",
                        label,
                        trimmed(config::scrubbed_lines(
                            config::first_bytes(r->out, kExcerpt, gh.known()), gh.known()))));
    }
    co_return v;
}

std::vector<std::string> pr_query(std::string_view query, std::int64_t pr) {
    return {"api",
            "graphql",
            "-F",
            "owner={owner}",
            "-F",
            "name={repo}",
            "-F",
            std::format("number={}", pr),
            "-f",
            std::format("query={}", query)};
}

asio::awaitable<std::expected<std::int64_t, std::string>>
resolve_pr(GhRunner& gh, std::optional<std::int64_t> pr, const std::filesystem::path& cwd) {
    if (pr) {
        co_return *pr;
    }
    auto v = co_await run_json(gh, {"pr", "view", "--json", "number"}, cwd);
    if (!v) {
        co_return std::unexpected(
            std::format("no PR for the current branch ({}); pass pr", v.error()));
    }
    const auto* n = at(*v, {"number"});
    if (n == nullptr || !n->is_int64()) {
        co_return std::unexpected(std::string("gh pr view: no number in the response; pass pr"));
    }
    co_return n->as_int64();
}

const json::value* at(const json::value& v, std::initializer_list<std::string_view> path) {
    const json::value* cur = &v;
    for (const auto key : path) {
        if (!cur->is_object()) {
            return nullptr;
        }
        cur = cur->as_object().if_contains(key);
        if (cur == nullptr) {
            return nullptr;
        }
    }
    return cur;
}

// A branch name as one path segment of a REST URL: '/' stays, as GitHub's compare reads it.
std::string url_segment(std::string_view name) {
    std::string out;
    for (const char ch : name) {
        const auto c = static_cast<unsigned char>(ch);
        if ((std::isalnum(c) != 0) || ch == '-' || ch == '_' || ch == '.' || ch == '/') {
            out += ch;
        } else {
            out += std::format("%{:02X}", c);
        }
    }
    return out;
}

std::string str_at(const json::value& v, std::initializer_list<std::string_view> path) {
    const auto* p = at(v, path);
    return p != nullptr && p->is_string() ? std::string(p->as_string()) : std::string();
}

asio::awaitable<std::expected<RepoInfo, std::string>> repo_info(GhRunner& gh,
                                                                const std::filesystem::path& cwd) {
    if (auto known = gh.state().repo(cwd)) {
        co_return std::move(*known);
    }
    constexpr std::string_view kRepoQuery =
        "query($owner: String!, $name: String!) { repository(owner: $owner, name: $name) { "
        "nameWithOwner defaultBranchRef { name } viewerPermission squashMergeAllowed "
        "mergeCommitAllowed rebaseMergeAllowed } }";
    std::vector<std::string> argv{"api",
                                  "graphql",
                                  "-F",
                                  "owner={owner}",
                                  "-F",
                                  "name={repo}",
                                  "-f",
                                  std::format("query={}", kRepoQuery)};
    auto v = co_await run_json(gh, std::move(argv), cwd);
    if (!v) {
        co_return std::unexpected(std::format("the repository could not be read: {}", v.error()));
    }
    RepoInfo info{.name_with_owner = str_at(*v, {"data", "repository", "nameWithOwner"}),
                  .default_branch = str_at(*v, {"data", "repository", "defaultBranchRef", "name"}),
                  .viewer_permission = str_at(*v, {"data", "repository", "viewerPermission"}),
                  .methods = {}};
    for (const auto& [key, method] : {std::pair{"squashMergeAllowed", "squash"},
                                      std::pair{"mergeCommitAllowed", "merge"},
                                      std::pair{"rebaseMergeAllowed", "rebase"}}) {
        const auto* allowed = at(*v, {"data", "repository", key});
        if (allowed != nullptr && allowed->is_bool() && allowed->as_bool()) {
            info.methods.emplace_back(method);
        }
    }
    if (info.name_with_owner.empty()) {
        co_return std::unexpected(std::string("the repository could not be read: no repository "
                                              "in GitHub's answer"));
    }
    gh.state().note_repo(cwd, info); // only a whole answer is kept: a failure is asked again
    co_return info;
}

} // namespace lol::tools::forge
