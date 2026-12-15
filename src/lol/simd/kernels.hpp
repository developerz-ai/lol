#pragma once

#include "lol/simd/simd.hpp"

#include <cstddef>
#include <cstdint>

// The dispatching entry points of kernels.cpp (Highway's widest target this CPU runs, or the one
// use_implementation chose). Internal to lol::simd: callers use simd.hpp.
namespace lol::simd::detail {

std::size_t vec_find_byte(const std::uint8_t* p, std::size_t n, std::uint8_t c);
std::size_t vec_find_either(const std::uint8_t* p, std::size_t n, std::uint8_t a, std::uint8_t b);
std::size_t vec_find_non_text(const std::uint8_t* p, std::size_t n);
// Needs 2 <= k <= n.
std::size_t
vec_find_literal(const std::uint8_t* h, std::size_t n, const std::uint8_t* s, std::size_t k);
// Candidates in [0, n - 1): the last byte has no successor here.
std::size_t vec_find_pairs(const std::uint8_t* p, std::size_t n, const MultiLiteral::Masks& m);
// The same, scalar: the reference, and the kernel on targets without a byte shuffle.
std::size_t scalar_find_pairs(const std::uint8_t* p, std::size_t n, const MultiLiteral::Masks& m);

} // namespace lol::simd::detail
