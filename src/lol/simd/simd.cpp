#include "lol/simd/simd.hpp"

#include "lol/simd/kernels.hpp"

#include <hwy/targets.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace lol::simd {

namespace {

// Set only by use_implementation (tests, bench); relaxed is enough for a flag nobody races.
std::atomic<bool> g_scalar{false};

bool scalar() noexcept {
    return g_scalar.load(std::memory_order_relaxed);
}

const std::uint8_t* bytes(std::string_view s) noexcept {
    return reinterpret_cast<const std::uint8_t*>(s.data());
}

bool non_text(char c) noexcept {
    const auto b = static_cast<unsigned char>(c);
    return b < 0x20 || b > 0x7E;
}

// One pattern start at byte `b0` followed by `b1`: the bucket bits all four nibbles agree on.
std::uint8_t pair_bits(const MultiLiteral::Masks& m, std::uint8_t b0, std::uint8_t b1) noexcept {
    return static_cast<std::uint8_t>(m.lo0.at(b0 & 0x0FU) & m.hi0.at(b0 >> 4U) &
                                     m.lo1.at(b1 & 0x0FU) & m.hi1.at(b1 >> 4U));
}

std::uint8_t head_bits(const MultiLiteral::Masks& m, std::uint8_t b0) noexcept {
    return static_cast<std::uint8_t>(m.lo0.at(b0 & 0x0FU) & m.hi0.at(b0 >> 4U));
}

} // namespace

std::size_t
detail::scalar_find_pairs(const std::uint8_t* p, std::size_t n, const MultiLiteral::Masks& m) {
    for (std::size_t i = 0; i + 1 < n; ++i) {
        if (pair_bits(m, p[i], p[i + 1]) != 0) {
            return i;
        }
    }
    return kNpos;
}

namespace {

// The kernels below look at the first kHead bytes one by one before they dispatch: a hit that
// close (escape-dense UI text, short SSE lines) costs less than the dispatch and the vector setup
// (bench: strip_ansi ran at 0.8x the scalar reference without it).
constexpr std::size_t kHead = 16;

// Index of the first byte of `s` matching `hit`, `vec` scanning the rest after kHead bytes.
template <class Hit, class Vec>
std::size_t find_first(std::string_view s, Hit hit, Vec vec) noexcept {
    const auto head = scalar() ? s.size() : std::min(s.size(), kHead);
    for (std::size_t i = 0; i < head; ++i) {
        if (hit(s[i])) {
            return i;
        }
    }
    if (head == s.size()) {
        return kNpos;
    }
    const auto at = vec(bytes(s) + head, s.size() - head);
    return at == kNpos ? kNpos : head + at;
}

} // namespace

std::size_t find_byte(std::string_view s, char c) noexcept {
    return find_first(
        s,
        [c](char x) { return x == c; },
        [c](const std::uint8_t* p, std::size_t n) {
            return detail::vec_find_byte(p, n, static_cast<std::uint8_t>(c));
        });
}

std::size_t find_either(std::string_view s, char a, char b) noexcept {
    return find_first(
        s,
        [a, b](char x) { return x == a || x == b; },
        [a, b](const std::uint8_t* p, std::size_t n) {
            return detail::vec_find_either(
                p, n, static_cast<std::uint8_t>(a), static_cast<std::uint8_t>(b));
        });
}

std::size_t find_non_text(std::string_view s) noexcept {
    return find_first(s, non_text, [](const std::uint8_t* p, std::size_t n) {
        return detail::vec_find_non_text(p, n);
    });
}

std::size_t find_literal(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.size() > haystack.size()) {
        return kNpos;
    }
    if (needle.empty()) {
        return 0;
    }
    if (needle.size() == 1) {
        return find_byte(haystack, needle.front());
    }
    if (scalar() && needle.size() <= kMaxFilteredNeedle) {
        const auto last = haystack.size() - needle.size();
        for (std::size_t i = 0; i <= last; ++i) {
            if (haystack.substr(i, needle.size()) == needle) {
                return i;
            }
        }
        return kNpos;
    }
    if (needle.size() > kMaxFilteredNeedle) {
        // A long needle could make the filter verify most of it at every position (all-'a' text,
        // a needle of 'a's ending in 'b'): two-way memmem stays linear.
        const void* at = ::memmem(haystack.data(), haystack.size(), needle.data(), needle.size());
        return at == nullptr
                   ? kNpos
                   : static_cast<std::size_t>(static_cast<const char*>(at) - haystack.data());
    }
    return detail::vec_find_literal(bytes(haystack), haystack.size(), bytes(needle), needle.size());
}

MultiLiteral::MultiLiteral(const std::vector<std::string>& patterns) {
    std::vector<std::pair<std::uint8_t, int>> fingerprints; // (first byte, second byte or -1)
    // Seen fingerprints: one bit per byte pair, then one per lone first byte (one-byte patterns),
    // so building stays linear in the number of patterns.
    std::vector<bool> seen(std::size_t{256} * 256 + 256);
    for (const auto& p : patterns) {
        if (p.empty()) {
            continue;
        }
        const auto b0 = static_cast<std::uint8_t>(p[0]);
        const int b1 = p.size() > 1 ? static_cast<unsigned char>(p[1]) : -1;
        const std::size_t key = b1 < 0 ? std::size_t{256} * 256 + b0
                                       : std::size_t{b0} * 256 + static_cast<unsigned>(b1);
        if (!seen[key]) {
            seen[key] = true;
            fingerprints.emplace_back(b0, b1);
        }
    }
    empty_ = fingerprints.empty();
    // Distinct fingerprints spread over the 8 buckets: a pair from two different buckets is
    // never a candidate, so more buckets mean fewer false candidates.
    for (std::size_t i = 0; i < fingerprints.size(); ++i) {
        const auto bit = static_cast<std::uint8_t>(1U << (i % 8));
        const auto [b0, b1] = fingerprints[i];
        masks_.lo0.at(b0 & 0x0FU) |= bit;
        masks_.hi0.at(b0 >> 4U) |= bit;
        for (std::size_t nib = 0; nib < 16; ++nib) {
            const auto b = static_cast<unsigned>(b1);
            if (b1 < 0 || (b & 0x0FU) == nib) {
                masks_.lo1.at(nib) |= bit;
            }
            if (b1 < 0 || (b >> 4U) == nib) {
                masks_.hi1.at(nib) |= bit;
            }
        }
    }
}

std::size_t MultiLiteral::find(std::string_view text, std::size_t from) const noexcept {
    if (empty_ || from >= text.size()) {
        return kNpos;
    }
    const auto* p = bytes(text);
    const std::size_t last = text.size() - 1;
    const auto at = scalar() ? detail::scalar_find_pairs(p + from, text.size() - from, masks_)
                             : detail::vec_find_pairs(p + from, text.size() - from, masks_);
    if (at != kNpos) {
        return from + at;
    }
    return head_bits(masks_, p[last]) != 0 ? last : kNpos;
}

namespace {

// What the CPU runs, best first. Read once, before use_implementation ever narrows Highway's
// target mask (it calls this first), so an active override never shrinks the list.
const std::vector<std::int64_t>& native_targets() {
    static const std::vector<std::int64_t> targets = hwy::SupportedAndGeneratedTargets();
    return targets;
}

} // namespace

std::vector<std::string> implementations() {
    std::vector<std::string> out{"scalar"};
    for (const auto target : native_targets()) {
        out.emplace_back(hwy::TargetName(target));
    }
    // Highway lists the best target first; widest last reads better in the bench table.
    std::reverse(out.begin() + 1, out.end());
    return out;
}

bool use_implementation(std::string_view name) {
    const auto& targets = native_targets();
    const auto it =
        std::ranges::find_if(targets, [&](std::int64_t t) { return name == hwy::TargetName(t); });
    if (!name.empty() && name != "scalar" && it == targets.end()) {
        return false; // unknown: the active implementation stays
    }
    // 0 is Highway's "no override": back to the best target the CPU supports.
    hwy::SetSupportedTargetsForTest(it == targets.end() ? 0 : *it);
    g_scalar.store(name == "scalar", std::memory_order_relaxed);
    return true;
}

std::string implementation() {
    if (scalar()) {
        return "scalar";
    }
    const auto targets = hwy::SupportedAndGeneratedTargets(); // best first; never empty
    return targets.empty() ? "none" : hwy::TargetName(targets.front());
}

} // namespace lol::simd
