#include "lol/provider/fuel.hpp"

#include "lol/config/host_order.hpp"
#include "lol/provider/json_util.hpp"
#include "lol/simd/utf8.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/experimental/concurrent_channel.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/parse.hpp>
#include <boost/system/error_code.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <exception>
#include <format>
#include <utility>

namespace lol::provider {

namespace asio = boost::asio;

namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;

constexpr auto kLongWait = std::chrono::minutes{1};
// The longest park a reset can ask for: a week's quota, and a day to spare. Past it the number is
// wrong (a stray date, a far year), and the call fails as an error the user sees.
constexpr auto kLongestPark = std::chrono::hours{24 * 8};
constexpr double kMaxDollars = 1e12; // anything larger is no money
// What is kept of a pool, as each reading() copies it: far more than any router has.
constexpr std::size_t kMaxSources = 64;
constexpr std::size_t kMaxWindows = 16; // of one source

// Reads exactly `width` digits at `pos`.
std::optional<int> digits(std::string_view s, std::size_t pos, std::size_t width) {
    if (pos + width > s.size()) {
        return std::nullopt;
    }
    int value = 0;
    const auto* first = s.data() + pos;
    const auto [ptr, ec] = std::from_chars(first, first + width, value);
    if (ec != std::errc{} || ptr != first + width) {
        return std::nullopt;
    }
    return value;
}

// Years a provider timestamp may carry. SystemTime counts nanoseconds from 1970 and holds about
// ±292 years; keeping dates inside 1970–2200 leaves room for offsets and for `t - now`.
constexpr int kFirstYear = 1970;
constexpr int kLastYear = 2200;

std::optional<SystemTime> make_time(int y, int mo, int d, int h, int mi, int s) {
    if (y < kFirstYear || y > kLastYear) {
        return std::nullopt;
    }
    const std::chrono::year_month_day ymd{std::chrono::year{y},
                                          std::chrono::month{static_cast<unsigned>(mo)},
                                          std::chrono::day{static_cast<unsigned>(d)}};
    if (!ymd.ok() || h > 23 || mi > 59 || s > 60) {
        return std::nullopt;
    }
    return std::chrono::sys_days{ymd} + std::chrono::hours{h} + std::chrono::minutes{mi} +
           seconds{s};
}

bool iequals(std::string_view a, std::string_view b) {
    return std::ranges::equal(
        a, b, [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
}

std::optional<double> to_double(std::string_view s) {
    double v = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    return ec == std::errc{} && ptr == s.data() + s.size() ? std::optional{v} : std::nullopt;
}

// A wait in milliseconds the clock can hold: finite, not negative, at most a century. Providers'
// numbers are untrusted; an out-of-range one is no hint at all, never an undefined cast.
std::optional<milliseconds> to_wait(double ms) {
    constexpr double kCentury = 100.0 * 365 * 24 * 3600 * 1000;
    if (!std::isfinite(ms) || ms < 0 || ms > kCentury) {
        return std::nullopt;
    }
    return milliseconds{std::llround(ms)};
}

// A Unix timestamp in seconds or milliseconds (told apart by size), within what SystemTime
// (nanoseconds since 1970) can represent.
std::optional<SystemTime> from_unix(std::int64_t value) {
    constexpr std::int64_t kMaxSeconds = 4'000'000'000; // year 2096
    constexpr std::int64_t kMinMillis = 1'000'000'000'000;
    if (value > 0 && value < kMaxSeconds) {
        return SystemTime{seconds{value}};
    }
    if (value >= kMinMillis && value < kMaxSeconds * 1000) {
        return SystemTime{milliseconds{value}};
    }
    return std::nullopt;
}

// A reset header is RFC 3339 (Anthropic), a duration from now (OpenAI style) or a Unix time
// (OpenRouter's free models, in milliseconds).
std::optional<SystemTime> parse_reset(std::string_view value, SystemTime now) {
    if (auto t = parse_rfc3339(value)) {
        return t;
    }
    if (auto d = parse_duration(value)) {
        return now + *d;
    }
    const auto unix = to_double(value);
    return unix && *unix >= 1e9 && *unix < 1e13 ? from_unix(static_cast<std::int64_t>(*unix))
                                                : std::nullopt;
}

// The first RFC 3339 timestamp a JSON body names under a reset key, searched depth-first.
std::optional<SystemTime> reset_in_json(const boost::json::value& v) {
    if (const auto* o = v.if_object()) {
        for (const auto& [key, value] : *o) {
            const std::string_view k = key;
            if (iequals(k, "resetAt") || iequals(k, "reset_at") || iequals(k, "resets_at")) {
                if (const auto* s = value.if_string()) {
                    if (auto t = parse_rfc3339(*s)) {
                        return t;
                    }
                }
                if (const auto* i = value.if_int64()) {
                    if (auto t = from_unix(*i)) {
                        return t;
                    }
                }
            }
            if (auto t = reset_in_json(value)) {
                return t;
            }
        }
    } else if (const auto* a = v.if_array()) {
        for (const auto& item : *a) {
            if (auto t = reset_in_json(item)) {
                return t;
            }
        }
    }
    return std::nullopt;
}

// Plain-text notices: "… session limit · resets at 2026-12-14T13:00:00Z", with a "T" or a space, a
// fraction, an offset or "UTC" after it. z.ai says no zone ("Your limit will reset at 2026-08-01
// 10:03:40") and means its own, UTC+8; words lol cannot read behind a time are no such notice.
std::optional<SystemTime> reset_in_text(std::string_view body) {
    constexpr std::string_view kWord = "eset"; // of "reset", "Resets"
    constexpr std::string_view kDay = "2026-08-01 ";
    constexpr std::string_view kStamp = "2026-08-01 10:03:40";
    constexpr std::size_t kNear = 40;
    for (auto pos = body.find(kWord); pos != std::string_view::npos;
         pos = body.find(kWord, pos + 1)) {
        const auto rest = body.substr(pos);
        for (std::size_t i = 0; i + kStamp.size() <= rest.size() && i < kNear; ++i) {
            if (std::isdigit(static_cast<unsigned char>(rest[i])) == 0) {
                continue;
            }
            // Everything a time is written with, whatever comes after it, less a full stop.
            const auto end = rest.find_first_not_of("0123456789:.+-Zz", i + kDay.size());
            auto stamp = rest.substr(i, end - i);
            stamp = stamp.substr(0, stamp.find_last_of("0123456789Zz") + 1);
            const auto after = rest.substr(i + stamp.size());
            const bool zoned = stamp.find_first_of("Zz+-", kStamp.size()) != stamp.npos ||
                               after.starts_with(" UTC") || after.starts_with(" GMT");
            std::string time{stamp};
            if (!zoned && rest[i + kDay.size() - 1] == ' ') {
                if (after.starts_with(' ')) {
                    continue;
                }
                time += "+08:00";
            }
            if (auto t = parse_rfc3339(time)) {
                return t;
            }
        }
    }
    return std::nullopt;
}

std::string percent_label(double fraction) {
    return std::format("{}% left", static_cast<int>(std::lround(fraction * 100)));
}

Error http_error(net::Response& r, const Endpoint& endpoint) {
    return Error{.kind = ErrorKind::http,
                 .status = static_cast<int>(r.status),
                 .message = "fuel reading failed",
                 .body = redact(std::move(r.body), endpoint),
                 .headers = decision_headers(std::move(r.headers), endpoint),
                 .provider = endpoint.name};
}

} // namespace

std::optional<SystemTime> parse_rfc3339(std::string_view t) {
    // YYYY-MM-DDTHH:MM:SS
    if (t.size() < 19 || t[4] != '-' || t[7] != '-' ||
        (t[10] != 'T' && t[10] != 't' && t[10] != ' ') || t[13] != ':' || t[16] != ':') {
        return std::nullopt;
    }
    const auto y = digits(t, 0, 4);
    const auto mo = digits(t, 5, 2);
    const auto d = digits(t, 8, 2);
    const auto h = digits(t, 11, 2);
    const auto mi = digits(t, 14, 2);
    const auto s = digits(t, 17, 2);
    if (!y || !mo || !d || !h || !mi || !s) {
        return std::nullopt;
    }
    auto time = make_time(*y, *mo, *d, *h, *mi, *s);
    if (!time) {
        return std::nullopt;
    }
    std::size_t pos = 19;
    if (pos < t.size() && t[pos] == '.') {
        std::size_t end = pos + 1;
        while (end < t.size() && std::isdigit(static_cast<unsigned char>(t[end])) != 0) {
            ++end;
        }
        const std::size_t width = std::min<std::size_t>(end - pos - 1, 3);
        auto ms = width == 0 ? std::nullopt : digits(t, pos + 1, width);
        if (!ms) {
            return std::nullopt;
        }
        for (std::size_t i = width; i < 3; ++i) {
            *ms *= 10;
        }
        *time += milliseconds{*ms};
        pos = end;
    }
    if (pos == t.size()) {
        return time; // no zone: treat as UTC
    }
    if ((t[pos] == 'Z' || t[pos] == 'z') && pos + 1 == t.size()) {
        return time;
    }
    if ((t[pos] == '+' || t[pos] == '-') && pos + 6 == t.size() && t[pos + 3] == ':') {
        const auto oh = digits(t, pos + 1, 2);
        const auto om = digits(t, pos + 4, 2);
        if (!oh || !om) {
            return std::nullopt;
        }
        const auto offset = std::chrono::hours{*oh} + std::chrono::minutes{*om};
        return t[pos] == '+' ? *time - offset : *time + offset;
    }
    return std::nullopt;
}

std::optional<SystemTime> parse_http_date(std::string_view t) {
    // "Wed, 21 Oct 2015 07:28:00 GMT"
    static constexpr std::array<std::string_view, 12> kMonths{
        "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    if (t.size() != 29 || t[3] != ',' || !t.ends_with(" GMT")) {
        return std::nullopt;
    }
    const auto d = digits(t, 5, 2);
    const auto* month = std::ranges::find(kMonths, t.substr(8, 3));
    const auto y = digits(t, 12, 4);
    const auto h = digits(t, 17, 2);
    const auto mi = digits(t, 20, 2);
    const auto s = digits(t, 23, 2);
    if (!d || month == kMonths.end() || !y || !h || !mi || !s) {
        return std::nullopt;
    }
    return make_time(*y, static_cast<int>(month - kMonths.begin()) + 1, *d, *h, *mi, *s);
}

std::optional<milliseconds> parse_duration(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    double total_ms = 0;
    while (!text.empty()) {
        std::size_t n = 0;
        while (n < text.size() &&
               (std::isdigit(static_cast<unsigned char>(text[n])) != 0 || text[n] == '.')) {
            ++n;
        }
        const auto number = to_double(text.substr(0, n));
        if (!number) {
            return std::nullopt;
        }
        text.remove_prefix(n);
        double unit = 0;
        if (text.starts_with("ms")) {
            unit = 1;
            text.remove_prefix(2);
        } else if (text.starts_with('h')) {
            unit = 3'600'000;
            text.remove_prefix(1);
        } else if (text.starts_with('m')) {
            unit = 60'000;
            text.remove_prefix(1);
        } else if (text.starts_with('s')) {
            unit = 1000;
            text.remove_prefix(1);
        } else {
            return std::nullopt;
        }
        total_ms += *number * unit;
    }
    return to_wait(total_ms);
}

namespace {

std::optional<milliseconds> told_wait(std::span<const net::Header> headers, SystemTime now) {
    if (const auto ms = net::find_header(headers, "retry-after-ms")) {
        if (const auto v = to_double(*ms)) {
            if (const auto wait = to_wait(*v)) {
                return wait; // an unusable value falls through to Retry-After
            }
        }
    }
    const auto value = net::find_header(headers, "retry-after");
    if (!value) {
        return std::nullopt;
    }
    if (const auto v = to_double(*value)) {
        return to_wait(*v * 1000);
    }
    if (const auto at = parse_http_date(*value)) {
        return std::max(milliseconds{0}, std::chrono::duration_cast<milliseconds>(*at - now));
    }
    return std::nullopt;
}

} // namespace

std::optional<milliseconds> retry_after(std::span<const net::Header> headers, SystemTime now) {
    // Past the longest park the number is wrong: no wait at all, never years of sleep.
    auto wait = told_wait(headers, now);
    return wait && *wait <= kLongestPark ? wait : std::nullopt;
}

namespace {

// Request and token windows, Anthropic's and OpenAI's spelling.
struct Window {
    std::string_view limit, remaining, reset;
};

constexpr std::array<Window, 7> kWindows{{
    {"anthropic-ratelimit-requests-limit",
     "anthropic-ratelimit-requests-remaining",
     "anthropic-ratelimit-requests-reset"},
    {"anthropic-ratelimit-tokens-limit",
     "anthropic-ratelimit-tokens-remaining",
     "anthropic-ratelimit-tokens-reset"},
    {"anthropic-ratelimit-input-tokens-limit",
     "anthropic-ratelimit-input-tokens-remaining",
     "anthropic-ratelimit-input-tokens-reset"},
    {"anthropic-ratelimit-output-tokens-limit",
     "anthropic-ratelimit-output-tokens-remaining",
     "anthropic-ratelimit-output-tokens-reset"},
    {"x-ratelimit-limit-requests", "x-ratelimit-remaining-requests", "x-ratelimit-reset-requests"},
    {"x-ratelimit-limit-tokens", "x-ratelimit-remaining-tokens", "x-ratelimit-reset-tokens"},
    {"x-ratelimit-limit", "x-ratelimit-remaining", "x-ratelimit-reset"},
}};

// The latest reset among windows at zero: quota decisions need every exhausted window (a request
// window back in 1 s does not help while the token window is empty for an hour).
std::optional<SystemTime> latest_exhausted_reset(std::span<const net::Header> headers,
                                                 SystemTime now) {
    std::optional<SystemTime> latest{};
    for (const auto& w : kWindows) {
        const auto remaining_text = net::find_header(headers, w.remaining);
        const auto remaining = remaining_text ? to_double(*remaining_text) : std::nullopt;
        const auto reset_text = net::find_header(headers, w.reset);
        if (!remaining || *remaining > 0 || !reset_text) {
            continue;
        }
        if (const auto reset = parse_reset(*reset_text, now)) {
            latest = latest ? std::max(*latest, *reset) : *reset;
        }
    }
    return latest;
}

} // namespace

std::optional<FuelReading> reading_from_rate_limit_headers(std::span<const net::Header> headers,
                                                           SystemTime now) {
    std::optional<FuelReading> scarcest{};
    for (const auto& w : kWindows) {
        const auto limit_text = net::find_header(headers, w.limit);
        const auto remaining_text = net::find_header(headers, w.remaining);
        if (!limit_text || !remaining_text) {
            continue;
        }
        const auto limit = to_double(*limit_text);
        const auto remaining = to_double(*remaining_text);
        if (!limit || !remaining || *limit <= 0) {
            continue;
        }
        const double fraction = std::clamp(*remaining / *limit, 0.0, 1.0);
        if (scarcest && scarcest->left_fraction.value_or(1.0) <= fraction) {
            continue;
        }
        std::optional<SystemTime> reset{};
        if (const auto r = net::find_header(headers, w.reset)) {
            reset = parse_reset(*r, now);
        }
        scarcest = FuelReading{.label = percent_label(fraction),
                               .left_fraction = fraction,
                               .reset_at = reset,
                               .exhausted = *remaining <= 0};
    }
    return scarcest;
}

bool sells_credit(std::string_view base_url) {
    return config::at_openrouter(base_url);
}

std::optional<FuelReading> reading_from_openrouter_key(std::string_view body) {
    boost::system::error_code ec{};
    const auto v = boost::json::parse(body, ec);
    const auto* root = ec ? nullptr : v.if_object();
    const auto* data = root != nullptr ? json::object_at(*root, "data") : nullptr;
    if (data == nullptr) {
        return std::nullopt;
    }
    // Of the caps on the key (its own, an admin's budget) the one that blocks first; the balance
    // behind them only an account key may read.
    const auto* cap = json::object_at(*data, "effective_budget");
    const auto limit =
        cap != nullptr ? json::number_at(*cap, "limit_usd") : json::number_at(*data, "limit");
    const auto left = cap != nullptr ? json::number_at(*cap, "remaining_usd")
                                     : json::number_at(*data, "limit_remaining");
    if (!limit || !left || !std::isfinite(*limit) || !std::isfinite(*left) || *limit <= 0 ||
        *limit > kMaxDollars || std::abs(*left) > kMaxDollars) {
        return std::nullopt; // no cap on this key: nothing to run out of
    }
    // Never `exhausted`: a 402 or 403 decides that, and free models go on without money.
    return FuelReading{.label =
                           std::format("${:.2f} of ${:.0f} left", std::max(*left, 0.0), *limit),
                       .left_fraction = std::clamp(*left / *limit, 0.0, 1.0),
                       .account = true};
}

std::string gateway_word(std::string_view said) {
    constexpr std::size_t kLongest = 64;
    return std::string{said.substr(0, simd::utf8_floor(said, kLongest))};
}

namespace {

// Accounts, never below zero, and no more than a sum of them can hold.
int accounts_at(const boost::json::object& o, std::string_view key) {
    constexpr std::int64_t kMost = 1'000'000;
    return static_cast<int>(std::clamp(json::int_at(o, key).value_or(0), std::int64_t{0}, kMost));
}

// {"subscription": 2, "metered": 1}: the class of most accounts, the first named of equals.
std::string most_billed(const boost::json::object& provider) {
    std::string most{};
    int accounts = 0;
    if (const auto* billing = json::object_at(provider, "billing")) {
        for (const auto& entry : *billing) {
            if (const int n = accounts_at(*billing, entry.key()); n > accounts) {
                accounts = n;
                most = gateway_word(entry.key());
            }
        }
    }
    return most;
}

// Money as a router writes it, a number: a string or a sum nobody has is none.
std::optional<double> dollars_at(const boost::json::object& o, std::string_view key) {
    const auto* v = o.if_contains(key);
    const auto usd = v != nullptr && v->is_number() ? json::number_at(o, key) : std::nullopt;
    return usd && *usd >= 0 && *usd <= kMaxDollars ? usd : std::nullopt;
}

std::vector<PoolWindow> windows_of(const boost::json::object& provider) {
    std::vector<PoolWindow> windows{};
    if (const auto* list = json::array_at(provider, "windows")) {
        for (const auto& w : *list) {
            if (windows.size() == kMaxWindows) {
                break;
            }
            const auto* window = w.if_object();
            if (window == nullptr) {
                continue;
            }
            const auto name = json::string_at(*window, "window");
            const auto used = json::number_at(*window, "used");
            if (name.empty() || !used || !std::isfinite(*used)) {
                continue;
            }
            windows.push_back({.name = gateway_word(name),
                               .used = std::clamp(*used, 0.0, 1.0),
                               .resets_at = parse_rfc3339(json::string_at(*window, "resets_at"))});
            const auto limit = dollars_at(*window, "limit_usd");
            const auto left = dollars_at(*window, "left_usd");
            if (limit && left && *limit > 0 && *left <= *limit) {
                windows.back().limit_usd = limit;
                windows.back().left_usd = left;
            }
        }
    }
    return windows;
}

// Without both counts it is no reading: a zero lol made up would say the source was not used.
std::optional<PoolUsage> usage_of(const boost::json::object& provider) {
    constexpr std::int64_t kMost = 1'000'000'000'000'000;
    const auto* usage = json::object_at(provider, "usage");
    if (usage == nullptr) {
        return std::nullopt;
    }
    const auto requests = json::int_at(*usage, "requests");
    const auto tokens = json::int_at(*usage, "tokens");
    if (!requests || !tokens) {
        return std::nullopt;
    }
    const auto cost = json::number_at(*usage, "cost_usd");
    return PoolUsage{.requests = std::clamp(*requests, std::int64_t{0}, kMost),
                     .tokens = std::clamp(*tokens, std::int64_t{0}, kMost),
                     .cost_usd = cost && *cost >= 0 && *cost <= kMaxDollars ? cost : std::nullopt};
}

std::optional<SystemTime> earliest_cooldown(const boost::json::object& provider) {
    std::optional<SystemTime> earliest{};
    if (const auto* cooling = json::array_at(provider, "cooling")) {
        for (const auto& c : *cooling) {
            const auto* entry = c.if_object();
            const auto until = entry != nullptr
                                   ? parse_rfc3339(json::string_at(*entry, "cooldown_until"))
                                   : std::nullopt;
            if (until) {
                earliest = earliest ? std::min(*earliest, *until) : *until;
            }
        }
    }
    return earliest;
}

} // namespace

std::optional<FuelReading> reading_from_router_providers(std::string_view body) {
    boost::system::error_code ec{};
    const auto v = boost::json::parse(body, ec);
    const auto* root = ec ? nullptr : v.if_object();
    const auto* data = root != nullptr ? json::array_at(*root, "data") : nullptr;
    if (data == nullptr) {
        return std::nullopt;
    }
    std::int64_t accounts = 0;
    std::int64_t available = 0;
    std::int64_t login = 0;
    std::optional<SystemTime> earliest{};
    std::vector<PoolSource> sources{};
    for (const auto& p : *data) {
        const auto* provider = p.if_object();
        if (provider == nullptr) {
            continue;
        }
        PoolSource source{
            .id = gateway_word(json::string_at(*provider, "id")),
            .billing = most_billed(*provider),
            .accounts = accounts_at(*provider, "accounts"),
            // A router older than the states says only what is available.
            .ready = accounts_at(*provider, provider->contains("active") ? "active" : "available"),
            .cooling = accounts_at(*provider, "cooling_down"),
            .exhausted = accounts_at(*provider, "exhausted"),
            .needs_login = accounts_at(*provider, "needs_reauth"),
            .disabled = accounts_at(*provider, "disabled"),
            .back_at = earliest_cooldown(*provider),
            .windows = windows_of(*provider),
            .usage = usage_of(*provider)};
        accounts += source.accounts;
        available += accounts_at(*provider, "available"); // a cooling account counts
        login += source.needs_login;
        if (source.back_at) {
            earliest = earliest ? std::min(*earliest, *source.back_at) : *source.back_at;
        }
        if (!source.id.empty() && sources.size() < kMaxSources) {
            sources.push_back(std::move(source));
        }
    }
    if (accounts <= 0) {
        return std::nullopt;
    }
    auto label = std::format("pool {}/{} ready", available, accounts);
    if (login > 0) {
        label += std::format(", {} needs login", login);
    }
    return FuelReading{.label = std::move(label),
                       .left_fraction =
                           static_cast<double>(available) / static_cast<double>(accounts),
                       .reset_at = earliest,
                       .exhausted = available == 0,
                       .account = true,
                       .sources = std::move(sources)};
}

std::optional<SystemTime> usage_limit_reset(const Error& error, SystemTime now) {
    // OpenRouter refuses with a 403 when a budget is spent, and names the day it starts anew.
    const bool budget = error.status == 403 && error.body.contains("\"limit_source\"");
    if ((error.status != 429 && error.status != 402 && error.status != 529 && !budget) ||
        over_rate_size(error)) { // 529: overloaded
        return std::nullopt;
    }
    if (error.status != 402 && !budget && out_of_credit(error)) {
        return std::nullopt; // the vendor's words for an empty balance: no clock fills it
    }
    // Every source is checked: a short Retry-After (retry in 5 s) can sit next to a body that
    // says the account's quota resets in an hour, and the quota is what decides.
    const auto long_enough = [&](std::optional<SystemTime> t) {
        return t && *t - now >= kLongWait && *t - now <= kLongestPark ? t : std::nullopt;
    };
    // An absolute reset is the server's clock: read against its own Date, so a skewed local
    // clock parks for as long as the server meant.
    const auto skew = [&] {
        const auto date = net::find_header(error.headers, "date");
        const auto told = date ? parse_http_date(*date) : std::nullopt;
        return told ? now - *told : SystemTime::duration{0};
    }();
    const auto server_time = [&](std::optional<SystemTime> t) {
        return t ? std::optional{*t + skew} : std::nullopt;
    };
    if (const auto wait = retry_after(error.headers, now)) {
        if (auto t = long_enough(now + *wait)) {
            return t;
        }
    }
    boost::system::error_code ec{};
    const auto v = boost::json::parse(error.body, ec);
    if (!ec) {
        if (auto t = long_enough(server_time(reset_in_json(v)))) {
            return t;
        }
    }
    // Plain text, or a JSON message string: "usage limit reached, resets at …".
    if (auto t = long_enough(server_time(reset_in_text(error.body)))) {
        return t;
    }
    return long_enough(latest_exhausted_reset(error.headers, now));
}

void FuelGauge::update(std::string_view provider, FuelReading reading) {
    const std::scoped_lock lock(mutex_);
    auto& known = readings_[std::string{provider}];
    if (!known.account || reading.account) {
        known = std::move(reading);
    }
}

void FuelGauge::mark_exhausted(std::string_view provider,
                               std::string_view model,
                               SystemTime until,
                               std::string accounts,
                               std::optional<std::uint64_t> seen) {
    const std::scoped_lock lock(mutex_);
    if (seen && *seen != asked_again_) {
        return;
    }
    spent_.insert_or_assign({std::string{provider}, std::string{model}},
                            Spent{.until = until, .accounts = std::move(accounts)});
}

std::string FuelGauge::accounts_of(std::string_view provider, std::string_view model) const {
    const std::scoped_lock lock(mutex_);
    const auto it = spent_.find({std::string{provider}, std::string{model}});
    return it != spent_.end() ? it->second.accounts : std::string{};
}

void FuelGauge::forget(std::string_view provider) {
    const std::scoped_lock lock(mutex_);
    if (const auto it = readings_.find(provider); it != readings_.end()) {
        readings_.erase(it);
    }
    std::erase_if(spent_, [provider](const auto& s) { return s.first.first == provider; });
}

void FuelGauge::ask_again() {
    std::vector<std::weak_ptr<std::function<void()>>> waiting;
    {
        const std::scoped_lock lock(mutex_);
        spent_.clear();
        for (auto& [_, reading] : readings_) {
            reading.exhausted = false; // what was left is still what the screen shows
        }
        ++asked_again_;
        waiting.swap(waiting_);
    }
    for (const auto& each : waiting) {
        if (const auto ring = each.lock()) {
            (*ring)();
        }
    }
}

std::uint64_t FuelGauge::asked_again() const {
    const std::scoped_lock lock(mutex_);
    return asked_again_;
}

asio::awaitable<bool> FuelGauge::wait_until(Clock& clock, SystemTime until, std::uint64_t seen) {
    using Bell = asio::experimental::concurrent_channel<void(boost::system::error_code)>;
    const auto ex = co_await asio::this_coro::executor;
    const auto bell = std::make_shared<Bell>(ex, 1); // a ring before the wait is kept
    const auto ring = std::make_shared<std::function<void()>>(
        [bell] { (void)bell->try_send(boost::system::error_code{}); });
    {
        const std::scoped_lock lock(mutex_);
        if (asked_again_ != seen) {
            co_return true;
        }
        std::erase_if(waiting_, [](const auto& gone) { return gone.expired(); });
        waiting_.push_back(ring);
    }
    auto awaited = co_await asio::experimental::make_parallel_group(
                       asio::co_spawn(ex, sleep_until(clock, until), asio::deferred),
                       bell->async_receive(asio::deferred))
                       .async_wait(asio::experimental::wait_for_one(), asio::use_awaitable);
    const auto& [order, failed, slept, no_ring] = awaited;
    if (order[0] == 1 && !no_ring) {
        co_return true;
    }
    if (failed) {
        std::rethrow_exception(failed);
    }
    co_return slept; // false: an Esc ended both
}

std::optional<FuelReading> FuelGauge::reading(std::string_view provider) const {
    const std::scoped_lock lock(mutex_);
    const auto it = readings_.find(provider);
    return it != readings_.end() ? std::optional{it->second} : std::nullopt;
}

std::optional<SystemTime> FuelGauge::exhausted_until(std::string_view provider,
                                                     std::string_view model,
                                                     SystemTime now) const {
    const std::scoped_lock lock(mutex_);
    std::optional<SystemTime> until{};
    if (const auto it = spent_.find({std::string{provider}, std::string{model}});
        it != spent_.end()) {
        until = it->second.until;
    }
    if (const auto it = readings_.find(provider);
        it != readings_.end() && it->second.exhausted && it->second.reset_at) {
        until = std::max(until, it->second.reset_at); // none is before every time
    }
    return until && *until > now ? until : std::nullopt;
}

boost::asio::awaitable<std::expected<std::optional<FuelReading>, Error>>
read_account(Transport& transport, const Endpoint& endpoint) {
    if (auto safe = check_endpoint(endpoint); !safe) {
        co_return std::unexpected(std::move(safe.error()));
    }
    const bool credit = sells_credit(endpoint.base_url);
    auto r = co_await transport.request(
        http_get(api_url(endpoint.base_url, credit ? "/key" : "/providers"),
                 auth_headers(endpoint.dialect, endpoint.key, endpoint.bearer)));
    if (!r) {
        co_return std::unexpected(from_net(r.error(), endpoint.name));
    }
    if (r->status != 200) {
        co_return std::unexpected(http_error(*r, endpoint));
    }
    co_return credit ? reading_from_openrouter_key(r->body)
                     : reading_from_router_providers(r->body);
}

} // namespace lol::provider
