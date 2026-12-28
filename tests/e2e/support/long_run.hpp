#pragma once

// What the long-run e2e tests (soak, scale) share: replies that report the request's size as
// their input, so lol sees its window fill and compacts, and a forge that opens and merges PRs.

#include "anthropic_sse.hpp"
#include "fake_provider.hpp"
#include "lol.hpp"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::e2e {

// An Anthropic SSE reply of `model`; with `request_bytes`, its input_tokens are a quarter of them,
// as a provider counts a request that size.
[[nodiscard]] HttpResponse
sized_sse(std::span<const Block> blocks, std::string_view model, std::size_t request_bytes = 0);

// A merge commit that starts nothing on its base branch.
inline constexpr std::string_view kNoChecks =
    R"({"data":{"repository":{"ref":null,"object":{"committedDate":"2026-12-14T10:05:00Z",)"
    R"("checkSuites":{"nodes":[]},"statusCheckRollup":null}}}})";

// Puts a logged-in `gh` first on `world`'s PATH: PRs open numbered 1, 2, …, their status is
// tests/fixtures/gh/status_green.json with that number, the base has nothing the head lacks, and
// every merge succeeds. Each call is appended to the returned log, one line of its arguments.
// `landed`: what it says of a merge commit, look after look, the last one from then on; lol looks
// 2000 times as often as in use (LOL_TEST_CLOCK_SPEED). `slow`: how long each such look takes.
[[nodiscard]] std::filesystem::path
with_fake_gh(LolWorld& world,
             const std::vector<std::string>& landed = {std::string(kNoChecks)},
             std::chrono::milliseconds slow = {});
// How often lol looked at what its last merge started.
[[nodiscard]] int looks_at_landed(const LolWorld& world);

} // namespace lol::e2e
