#include "lol/ui/format.hpp"

#include "lol/ui/text.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <format>

namespace lol::ui::show {

namespace {

// `x` (≥ 1) with ≤ 3 significant digits and no trailing `.0`.
std::string three_digits(double x) {
    auto s = x < 100.0 ? std::format("{:.1f}", x) : std::format("{:.0f}", x);
    if (s.ends_with(".0")) {
        s.resize(s.size() - 2);
    }
    return s;
}

std::tm local_tm(std::chrono::system_clock::time_point t) {
    const std::time_t tt = std::chrono::system_clock::to_time_t(t);
    std::tm tm{};
    if (localtime_r(&tt, &tm) == nullptr) {
        return std::tm{}; // out of range for the calendar: shows as 00:00, never garbage
    }
    return tm;
}

std::chrono::sys_days date_of(const std::tm& tm) {
    return std::chrono::year{tm.tm_year + 1900} /
           std::chrono::month{static_cast<unsigned>(tm.tm_mon) + 1} /
           std::chrono::day{static_cast<unsigned>(tm.tm_mday)};
}

// One end of a range, no finer than such a guess is: `35m`, `1h`, `2h30m`, `1d04h`.
std::string rough(std::int64_t minutes, bool up) {
    const std::int64_t step = minutes < 20 ? 1 : minutes < 120 ? 5 : minutes < 600 ? 30 : 60;
    const auto whole = std::chrono::minutes{(minutes + (up ? step - 1 : 0)) / step * step};
    auto out = duration(whole);
    if (whole < std::chrono::days{1} && out.ends_with("h00m")) {
        out.resize(out.size() - 3);
    }
    return out;
}

} // namespace

std::string tokens(std::uint64_t n) {
    if (n < 1000) {
        return std::to_string(n);
    }
    static constexpr std::array kUnits{'k', 'M', 'B', 'T'};
    auto x = static_cast<double>(n);
    std::size_t unit = 0;
    x /= 1000.0;
    while (unit + 1 < kUnits.size()) {
        // Round the way it will print; 999.95k prints as 1M, not 1000k.
        const double shown = x < 100.0 ? std::round(x * 10.0) / 10.0 : std::round(x);
        if (shown < 1000.0) {
            break;
        }
        x /= 1000.0;
        ++unit;
    }
    return three_digits(x) + kUnits.at(unit);
}

std::string duration(std::chrono::seconds d) {
    using std::chrono::days;
    using std::chrono::hours;
    using std::chrono::minutes;
    if (d < std::chrono::seconds{0}) {
        d = std::chrono::seconds{0};
    }
    if (d < minutes{1}) {
        return std::format("{}s", d.count());
    }
    if (d < hours{1}) {
        return std::format("{}m", std::chrono::duration_cast<minutes>(d).count());
    }
    if (d < days{1}) {
        const auto h = std::chrono::duration_cast<hours>(d);
        const auto m = std::chrono::duration_cast<minutes>(d - h);
        return std::format("{}h{:02}m", h.count(), m.count());
    }
    const auto dd = std::chrono::duration_cast<days>(d);
    const auto h = std::chrono::duration_cast<hours>(d - dd);
    return std::format("{}d{:02}h", dd.count(), h.count());
}

std::string eta(std::optional<std::chrono::seconds> d, std::optional<std::chrono::seconds> range) {
    if (!d) {
        return "?";
    }
    if (range && *range * 4 > *d) {
        const auto high = rough(((*d + *range).count() + 59) / 60, true);
        const auto low = (*d - *range).count() / 60;
        if (low < 1) {
            return "<" + high;
        }
        return rough(low, false) + "–" + high;
    }
    // An estimate never claims seconds of precision: round up to whole minutes.
    const auto minutes = (d->count() + 59) / 60;
    return "~" + duration(std::chrono::minutes{std::max<std::int64_t>(minutes, 1)});
}

std::string money(double usd, bool about) {
    if (usd < 0.005) {
        return "<$0.01";
    }
    const std::string_view mark = about ? "~" : "";
    return usd >= 99.995 ? std::format("{}${:.0f}", mark, usd)
                         : std::format("{}${:.2f}", mark, usd);
}

std::string money_short(double usd, bool about) {
    return usd < 1 ? "<$1" : std::format("{}${:.0f}", about ? "~" : "", usd);
}

std::string price(double usd) {
    if (usd > 0 && usd < 0.0005) {
        return "<$0.001";
    }
    const auto cents = std::llround(usd * 100);
    if (usd < 1 && std::llround(usd * 1000) != cents * 10) {
        return std::format("${:.3f}", usd);
    }
    return cents % 100 == 0 ? std::format("${}", cents / 100) : std::format("${:.2f}", usd);
}

std::string ago(std::chrono::seconds d) {
    const auto s = d.count();
    if (s < 60) {
        return "just now";
    }
    if (s < 3600) {
        return std::format("{} min ago", s / 60);
    }
    if (s < 86400) {
        return std::format("{} h ago", s / 3600);
    }
    if (s < 172'800) { // under two days
        return "yesterday";
    }
    return std::format("{} days ago", s / 86400);
}

std::string clock_hm(std::chrono::system_clock::time_point t) {
    const auto tm = local_tm(t);
    return std::format("{:02}:{:02}", tm.tm_hour, tm.tm_min);
}

std::chrono::system_clock::time_point day_start(std::chrono::system_clock::time_point t) {
    const auto day = date_of(local_tm(t));
    // Looked for, not computed: the clocks may change at midnight, by an hour or by half of one.
    std::chrono::sys_seconds before = day - std::chrono::days{1}; // no clock is that far ahead
    auto start = std::chrono::floor<std::chrono::seconds>(t);
    while (start - before > std::chrono::seconds{1}) {
        const auto middle = before + (start - before) / 2;
        (date_of(local_tm(middle)) < day ? before : start) = middle;
    }
    // Where the clocks go back over midnight a little after it, the day has begun twice.
    const auto before_change =
        day - std::chrono::seconds{local_tm(day - std::chrono::days{1}).tm_gmtoff};
    return before_change < start && date_of(local_tm(before_change)) == day ? before_change : start;
}

std::string day_hm(std::chrono::system_clock::time_point t,
                   std::chrono::system_clock::time_point now) {
    auto at = clock_hm(t);
    const auto day = local_tm(t);
    const auto ahead = (date_of(day) - date_of(local_tm(now))).count();
    if (ahead == 0) {
        return at;
    }
    if (ahead == 1) {
        return "tomorrow " + at;
    }
    const bool this_week = ahead > 1 && ahead < 7;
    std::array<char, 16> name{};
    const auto n = std::strftime(name.data(), name.size(), this_week ? "%a" : "%b", &day);
    const std::string_view said{name.data(), n};
    return this_week ? std::format("{} {}", said, at)
                     : std::format("{} {} {}", said, day.tm_mday, at); // not %e: it pads
}

std::string one_line(std::string_view said) {
    auto out = text::sanitize(said);
    std::ranges::replace(out, '\n', ' ');
    return out;
}

std::string whole_facts(std::string_view facts, std::size_t cols) {
    while (text::width(facts) > cols) {
        const auto cut = facts.rfind(" · ");
        if (cut == std::string_view::npos) {
            return {};
        }
        facts = facts.substr(0, cut);
    }
    return std::string{facts};
}

std::string_view model(std::string_view ref) {
    const auto slash = ref.rfind('/');
    return slash == std::string_view::npos ? ref : ref.substr(slash + 1);
}

} // namespace lol::ui::show
