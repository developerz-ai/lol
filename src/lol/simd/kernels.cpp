// The SIMD kernels, compiled once per Highway target: foreach_target.h re-includes this file for
// each one, so everything between the HWY_*_NAMESPACE markers exists once per target and the
// HWY_ONCE part (the dispatch) once. Every loop reads whole vectors only while they fit, and the
// tail with LoadN (no read past the end: the sanitizers check it).

// NOLINTBEGIN(cppcoreguidelines-macro-usage): Highway's per-target compilation is macro driven.
#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "lol/simd/kernels.cpp"
// NOLINTEND(cppcoreguidelines-macro-usage)
#include "lol/simd/kernels.hpp"

#include <hwy/foreach_target.h> // IWYU pragma: keep
#include <hwy/highway.h>

#include <cstring>

HWY_BEFORE_NAMESPACE();

namespace lol::simd::HWY_NAMESPACE {
namespace {

namespace hn = hwy::HWY_NAMESPACE;

using D = hn::ScalableTag<std::uint8_t>;
using V = hn::Vec<D>;
using M = hn::Mask<D>;

// The first set lane of `m` at offset `at`, or kNpos.
inline std::size_t first(D d, M m, std::size_t at) {
    const auto lane = hn::FindFirstTrue(d, m);
    return lane < 0 ? kNpos : at + static_cast<std::size_t>(lane);
}

// Scans `n` bytes with `hit(v) -> mask`, four vectors per step while they fit.
template <class Hit>
std::size_t scan(const std::uint8_t* p, std::size_t n, Hit hit) {
    const D d;
    const std::size_t lanes = hn::Lanes(d);
    std::size_t i = 0;
    for (; i + 4 * lanes <= n; i += 4 * lanes) {
        const M m0 = hit(hn::LoadU(d, p + i));
        const M m1 = hit(hn::LoadU(d, p + i + lanes));
        const M m2 = hit(hn::LoadU(d, p + i + (2 * lanes)));
        const M m3 = hit(hn::LoadU(d, p + i + (3 * lanes)));
        if (!hn::AllFalse(d, hn::Or(hn::Or(m0, m1), hn::Or(m2, m3)))) {
            if (!hn::AllFalse(d, m0)) {
                return first(d, m0, i);
            }
            if (!hn::AllFalse(d, m1)) {
                return first(d, m1, i + lanes);
            }
            if (!hn::AllFalse(d, m2)) {
                return first(d, m2, i + (2 * lanes));
            }
            return first(d, m3, i + (3 * lanes));
        }
    }
    for (; i + lanes <= n; i += lanes) {
        if (const auto at = first(d, hit(hn::LoadU(d, p + i)), i); at != kNpos) {
            return at;
        }
    }
    if (i < n) {
        const std::size_t rest = n - i;
        return first(d, hn::And(hit(hn::LoadN(d, p + i, rest)), hn::FirstN(d, rest)), i);
    }
    return kNpos;
}

} // namespace

static std::size_t find_byte(const std::uint8_t* p, std::size_t n, std::uint8_t c) {
    const D d;
    const V vc = hn::Set(d, c);
    return scan(p, n, [&](V v) { return hn::Eq(v, vc); });
}

static std::size_t
find_either(const std::uint8_t* p, std::size_t n, std::uint8_t a, std::uint8_t b) {
    const D d;
    const V va = hn::Set(d, a);
    const V vb = hn::Set(d, b);
    return scan(p, n, [&](V v) { return hn::Or(hn::Eq(v, va), hn::Eq(v, vb)); });
}

static std::size_t find_non_text(const std::uint8_t* p, std::size_t n) {
    const D d;
    const V space = hn::Set(d, std::uint8_t{0x20});
    const V tilde = hn::Set(d, std::uint8_t{0x7E});
    return scan(p, n, [&](V v) { return hn::Or(hn::Lt(v, space), hn::Gt(v, tilde)); });
}

// Muła's generic SIMD substring search: a window can only match where its first and last bytes
// do; only those positions are compared in full. Needs needle size >= 2.
static std::size_t
find_literal(const std::uint8_t* h, std::size_t n, const std::uint8_t* s, std::size_t k) {
    const D d;
    const std::size_t lanes = hn::Lanes(d);
    const V head = hn::Set(d, s[0]);
    const V tail = hn::Set(d, s[k - 1]);
    const auto verify = [&](M m, std::size_t at) -> std::size_t {
        while (!hn::AllFalse(d, m)) {
            const auto lane = static_cast<std::size_t>(hn::FindFirstTrue(d, m));
            if (std::memcmp(h + at + lane + 1, s + 1, k - 2) == 0) {
                return at + lane;
            }
            m = hn::AndNot(hn::FirstN(d, lane + 1), m);
        }
        return kNpos;
    };
    const std::size_t last = n - k; // the last start
    std::size_t i = 0;
    for (; i + lanes <= last + 1; i += lanes) {
        const M m =
            hn::And(hn::Eq(hn::LoadU(d, h + i), head), hn::Eq(hn::LoadU(d, h + i + k - 1), tail));
        if (const auto at = verify(m, i); at != kNpos) {
            return at;
        }
    }
    if (i <= last) {
        const std::size_t rest = last + 1 - i; // starts left, fewer than a vector
        const M m = hn::And(hn::And(hn::Eq(hn::LoadN(d, h + i, rest), head),
                                    hn::Eq(hn::LoadN(d, h + i + k - 1, rest), tail)),
                            hn::FirstN(d, rest));
        return verify(m, i);
    }
    return kNpos;
}

// Teddy with two-byte fingerprints: a lane is a candidate when the bucket bits looked up by the
// nibbles of its byte and of the next byte share a bucket. Positions [from, n - 1) only: the last
// byte has no successor and is the caller's.
static std::size_t
find_pairs(const std::uint8_t* p, std::size_t n, const MultiLiteral::Masks& masks) {
#if (HWY_ARCH_X86 && HWY_TARGET == HWY_SSE2) || HWY_TARGET == HWY_EMU128 || HWY_TARGET == HWY_SCALAR
    // No byte shuffle on these targets: Highway emulates it lane by lane, 4x slower than scalar
    // (bench: 0.25 vs 1.06 GB/s on SSE2).
    return detail::scalar_find_pairs(p, n, masks);
#else
    const D d;
    const std::size_t lanes = hn::Lanes(d);
    const V lo0 = hn::LoadDup128(d, masks.lo0.data());
    const V hi0 = hn::LoadDup128(d, masks.hi0.data());
    const V lo1 = hn::LoadDup128(d, masks.lo1.data());
    const V hi1 = hn::LoadDup128(d, masks.hi1.data());
    const V nibble = hn::Set(d, std::uint8_t{0x0F});
    const V zero = hn::Zero(d);
    const auto hit = [&](V b0, V b1) {
        const V m0 = hn::And(hn::TableLookupBytes(lo0, hn::And(b0, nibble)),
                             hn::TableLookupBytes(hi0, hn::ShiftRight<4>(b0)));
        const V m1 = hn::And(hn::TableLookupBytes(lo1, hn::And(b1, nibble)),
                             hn::TableLookupBytes(hi1, hn::ShiftRight<4>(b1)));
        return hn::Ne(hn::And(m0, m1), zero);
    };
    if (n < 2) {
        return kNpos;
    }
    const std::size_t starts = n - 1;
    std::size_t i = 0;
    for (; i + lanes <= starts; i += lanes) {
        if (const auto at = first(d, hit(hn::LoadU(d, p + i), hn::LoadU(d, p + i + 1)), i);
            at != kNpos) {
            return at;
        }
    }
    if (i < starts) {
        const std::size_t rest = starts - i;
        const M m = hn::And(hit(hn::LoadN(d, p + i, rest), hn::LoadN(d, p + i + 1, rest)),
                            hn::FirstN(d, rest));
        return first(d, m, i);
    }
    return kNpos;
#endif
}

} // namespace lol::simd::HWY_NAMESPACE

HWY_AFTER_NAMESPACE();

#if HWY_ONCE

namespace lol::simd::detail {

HWY_EXPORT(find_byte);
HWY_EXPORT(find_either);
HWY_EXPORT(find_non_text);
HWY_EXPORT(find_literal);
HWY_EXPORT(find_pairs);

std::size_t vec_find_byte(const std::uint8_t* p, std::size_t n, std::uint8_t c) {
    return HWY_DYNAMIC_DISPATCH(find_byte)(p, n, c);
}

std::size_t vec_find_either(const std::uint8_t* p, std::size_t n, std::uint8_t a, std::uint8_t b) {
    return HWY_DYNAMIC_DISPATCH(find_either)(p, n, a, b);
}

std::size_t vec_find_non_text(const std::uint8_t* p, std::size_t n) {
    return HWY_DYNAMIC_DISPATCH(find_non_text)(p, n);
}

std::size_t
vec_find_literal(const std::uint8_t* h, std::size_t n, const std::uint8_t* s, std::size_t k) {
    return HWY_DYNAMIC_DISPATCH(find_literal)(h, n, s, k);
}

std::size_t vec_find_pairs(const std::uint8_t* p, std::size_t n, const MultiLiteral::Masks& m) {
    return HWY_DYNAMIC_DISPATCH(find_pairs)(p, n, m);
}

} // namespace lol::simd::detail

#endif // HWY_ONCE
