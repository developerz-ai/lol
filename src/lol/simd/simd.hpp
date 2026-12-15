#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Byte-scanning kernels for the hot paths (16 § SIMD): the SSE line scan, the UI's text
// sanitizer and width, and the literal searches. Each kernel is compiled for every SIMD target
// Highway knows (SSE2 … AVX-512 on x86_64, NEON/SVE on aarch64) and picked at run time from the
// CPU, so one static musl binary runs everywhere at the widest width the CPU has. A plain scalar
// reference implements the same contract; tests prove every target equal to it.
namespace lol::simd {

inline constexpr std::size_t kNpos = std::string_view::npos;
inline constexpr std::size_t kMaxFilteredNeedle = 64;

// Index of the first `c` in `s`, or kNpos.
[[nodiscard]] std::size_t find_byte(std::string_view s, char c) noexcept;

// Index of the first byte of `s` equal to `a` or `b`, or kNpos.
[[nodiscard]] std::size_t find_either(std::string_view s, char a, char b) noexcept;

// Index of the first byte of `s` that is not printable ASCII (below 0x20, 0x7F, or 0x80 and
// above: controls, escapes and every UTF-8 lead or continuation byte), or kNpos. A run before it
// is plain text: one column per byte, safe to copy to a terminal as is.
[[nodiscard]] std::size_t find_non_text(std::string_view s) noexcept;

// Index of the first occurrence of `needle` in `haystack`, or kNpos. An empty needle is at 0.
// Linear time: needles up to kMaxFilteredNeedle bytes use the SIMD first/last-byte filter (at most
// that many bytes compared per position); longer ones use libc's two-way memmem.
[[nodiscard]] std::size_t find_literal(std::string_view haystack, std::string_view needle) noexcept;

// Prefilter for many literals at once (Teddy-style: the first two bytes of every pattern, in up
// to 8 buckets, matched by nibble lookups). find() returns positions where some pattern may
// start; a caller verifies them. It never skips a real match: every start of a pattern is a
// candidate, including a start in the last byte of the text (whose second byte is not there yet,
// so a stream that holds its tail back finds it again with the next chunk).
class MultiLiteral {
public:
    // No patterns: find() never returns a candidate.
    MultiLiteral() = default;
    // Empty patterns are ignored. A one-byte pattern matches any following byte.
    explicit MultiLiteral(const std::vector<std::string>& patterns);

    // The first candidate position at or after `from`, or kNpos.
    [[nodiscard]] std::size_t find(std::string_view text, std::size_t from = 0) const noexcept;

    // The tables, laid out for the kernels: lo/hi nibble of byte 0, then lo/hi nibble of byte 1.
    struct Masks {
        std::array<std::uint8_t, 16> lo0{};
        std::array<std::uint8_t, 16> hi0{};
        std::array<std::uint8_t, 16> lo1{};
        std::array<std::uint8_t, 16> hi1{};
    };

private:
    Masks masks_;
    bool empty_ = true;
};

// The implementations this CPU can run: "scalar" (the reference) first, then every compiled SIMD
// target it supports (e.g. "SSE2", "AVX2", "NEON"), widest last.
[[nodiscard]] std::vector<std::string> implementations();

// Routes every kernel to one of implementations(); an empty name restores the default (the
// widest target). False for an unknown name. Tests and bench only: it must not race kernel calls.
bool use_implementation(std::string_view name);

// The implementation kernels run on now.
[[nodiscard]] std::string implementation();

} // namespace lol::simd
