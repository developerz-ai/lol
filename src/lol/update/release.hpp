#pragma once

#include "lol/update/error.hpp"
#include "lol/update/semver.hpp"

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::update {

// The release target this binary was built for: the asset is `lol-<target>.gz`.
#if defined(__linux__) && defined(__x86_64__)
inline constexpr std::string_view kTarget = "linux-x86_64";
#elif defined(__linux__) && defined(__aarch64__)
inline constexpr std::string_view kTarget = "linux-aarch64";
#elif defined(__APPLE__) && defined(__aarch64__)
inline constexpr std::string_view kTarget = "macos-aarch64";
#else
#error                                                                                             \
    "lol releases are for Linux x86_64 / aarch64 and macOS on Apple silicon only (docs/decisions/022-macos-arm64.md)"
#endif

inline constexpr std::string_view kSumsAsset = "SHA256SUMS";
inline constexpr std::string_view kSignatureAsset = "SHA256SUMS.sig";

struct Asset {
    std::string name;
    std::string url; // browser_download_url (redirects to the CDN)
};

struct Release {
    std::string tag;
    SemVer version;
    std::string notes; // the release body (markdown)
    std::vector<Asset> assets;

    [[nodiscard]] const Asset* asset(std::string_view name) const;
};

[[nodiscard]] std::string binary_asset_name(std::string_view target);

// One release object, as `GET /repos/{owner}/{repo}/releases/latest` returns it.
[[nodiscard]] std::expected<Release, Error> parse_release(std::string_view json);

// The newest non-draft release (pre-releases included) from `GET .../releases`.
[[nodiscard]] std::expected<Release, Error> parse_newest_release(std::string_view json);

// The lowercase hex SHA-256 listed for `name` in a `sha256sum` output, if any.
[[nodiscard]] std::expected<std::optional<std::string>, Error> find_checksum(std::string_view sums,
                                                                             std::string_view name);

// The opening of the release notes, for the post-update message: at most `max_lines` non-empty
// lines, cut where a section, list item or paragraph starts and never right after a heading;
// one block longer than the limit is cut at the limit. When anything was cut, a last line points
// to `page` for the rest.
[[nodiscard]] std::string
notes_head(std::string_view notes, std::size_t max_lines, std::string_view page);

} // namespace lol::update
