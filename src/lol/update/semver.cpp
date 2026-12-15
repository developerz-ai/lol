#include "lol/update/semver.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <ranges>
#include <tuple>

namespace lol::update {

namespace {

std::optional<std::uint64_t> parse_number(std::string_view text) {
    if (text.empty() || (text.size() > 1 && text.front() == '0')) {
        return std::nullopt;
    }
    std::uint64_t value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || end != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

bool all_digits(std::string_view s) {
    return !s.empty() && std::ranges::all_of(s, [](char c) { return c >= '0' && c <= '9'; });
}

bool valid_identifier(std::string_view s) {
    return !s.empty() && std::ranges::all_of(s, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               c == '-';
    });
}

std::strong_ordering compare_identifier(std::string_view a, std::string_view b) {
    const bool an = all_digits(a);
    const bool bn = all_digits(b);
    if (an && bn) {
        if (a.size() != b.size()) {
            return a.size() <=> b.size();
        }
        return a <=> b;
    }
    if (an != bn) {
        return an ? std::strong_ordering::less : std::strong_ordering::greater;
    }
    return a <=> b;
}

} // namespace

std::string SemVer::str() const {
    std::string out =
        std::to_string(major) + '.' + std::to_string(minor) + '.' + std::to_string(patch);
    if (!pre.empty()) {
        out += '-';
        out += pre;
    }
    return out;
}

std::optional<SemVer> parse_semver(std::string_view text) {
    if (text.starts_with('v')) {
        text.remove_prefix(1);
    }
    if (const auto plus = text.find('+'); plus != std::string_view::npos) {
        text = text.substr(0, plus);
    }
    std::string_view pre;
    if (const auto dash = text.find('-'); dash != std::string_view::npos) {
        pre = text.substr(dash + 1);
        text = text.substr(0, dash);
        if (pre.empty()) {
            return std::nullopt;
        }
        for (const auto part : std::views::split(pre, '.')) {
            if (!valid_identifier(std::string_view{part.begin(), part.end()})) {
                return std::nullopt;
            }
        }
    }
    SemVer v;
    const std::array<std::uint64_t*, 3> fields{&v.major, &v.minor, &v.patch};
    std::size_t n = 0;
    for (const auto part : std::views::split(text, '.')) {
        if (n == 3) {
            return std::nullopt;
        }
        const auto number = parse_number(std::string_view{part.begin(), part.end()});
        if (!number) {
            return std::nullopt;
        }
        *fields.at(n++) = *number;
    }
    if (n != 3) {
        return std::nullopt;
    }
    v.pre = std::string{pre};
    return v;
}

std::strong_ordering compare(const SemVer& a, const SemVer& b) {
    if (const auto c = std::tie(a.major, a.minor, a.patch) <=> std::tie(b.major, b.minor, b.patch);
        std::is_neq(c)) {
        return c;
    }
    if (a.pre.empty() && b.pre.empty()) {
        return std::strong_ordering::equal;
    }
    if (a.pre.empty() || b.pre.empty()) {
        return a.pre.empty() ? std::strong_ordering::greater : std::strong_ordering::less;
    }
    auto as = std::views::split(std::string_view{a.pre}, '.');
    auto bs = std::views::split(std::string_view{b.pre}, '.');
    auto ai = as.begin();
    auto bi = bs.begin();
    for (; ai != as.end() && bi != bs.end(); ++ai, ++bi) {
        const auto c = compare_identifier(std::string_view{(*ai).begin(), (*ai).end()},
                                          std::string_view{(*bi).begin(), (*bi).end()});
        if (std::is_neq(c)) {
            return c;
        }
    }
    if (ai != as.end()) {
        return std::strong_ordering::greater;
    }
    return bi != bs.end() ? std::strong_ordering::less : std::strong_ordering::equal;
}

} // namespace lol::update
