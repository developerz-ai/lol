#include "lol/ui/format.hpp"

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

std::string eta(std::optional<std::chrono::seconds> d) {
    if (!d) {
        return "?";
    }
    // An estimate never claims seconds of precision: round up to whole minutes.
    const auto minutes = (d->count() + 59) / 60;
    return "~" + duration(std::chrono::minutes{std::max<std::int64_t>(minutes, 1)});
}

std::string money(double usd) {
    if (usd < 0.005) {
        return "<$0.01";
    }
    if (usd >= 99.995) {
        return std::format("${:.0f}", usd);
    }
    return std::format("${:.2f}", usd);
}

std::string money_short(double usd) {
    if (usd < 0.5) {
        return "<$1";
    }
    return std::format("${:.0f}", usd);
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

std::string clock_hms(std::chrono::system_clock::time_point t) {
    const auto tm = local_tm(t);
    return std::format("{:02}:{:02}:{:02}", tm.tm_hour, tm.tm_min, tm.tm_sec);
}

std::string log_line(const LogLine& line, const Style& style) {
    std::string head = "[";
    head += line.model;
    head += ' ';
    head += style.paint(Tone::cyan, line.agent);
    if (!line.step.empty()) {
        head += ' ';
        head += style.paint(Tone::magenta, line.step);
    }
    head += ' ';
    head += style.paint(Tone::dim, line.time);
    head += "] ";
    head += line.text;
    return head;
}

} // namespace lol::ui::show
