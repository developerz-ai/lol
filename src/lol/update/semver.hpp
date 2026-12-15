#pragma once

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace lol::update {

// Semantic version 2.0.0 (build metadata ignored). Precedence follows the spec: a pre-release
// sorts below its release, identifiers compare numerically when both are numeric.
struct SemVer {
    std::uint64_t major = 0;
    std::uint64_t minor = 0;
    std::uint64_t patch = 0;
    std::string pre; // "rc.1", empty for a release

    [[nodiscard]] std::string str() const;
};

// Accepts an optional leading `v` (`v0.1.0`, the tag form).
[[nodiscard]] std::optional<SemVer> parse_semver(std::string_view text);

[[nodiscard]] std::strong_ordering compare(const SemVer& a, const SemVer& b);

} // namespace lol::update
