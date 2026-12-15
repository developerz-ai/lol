#pragma once

#include "lol/ui/error.hpp"
#include "lol/ui/keys.hpp"
#include "lol/ui/screen.hpp"
#include "lol/ui/style.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The few screens lol drives itself: the fuzzy picker (`/model`, `/resume`) and the up-front
// picks (10-ui § Up-front picks). Each is a pure state machine (keys in, rows out) plus a small
// loop that runs it on a Screen with a KeySource.
namespace lol::ui {

// fzf-style score of `candidate` for `query`: every space-separated term must match as an ordered
// subsequence (case-insensitive); word starts, `/`-`-`-`_` boundaries and consecutive runs score
// higher, gaps lower. nullopt = no match. An empty query matches everything with 0.
[[nodiscard]] std::optional<int> fuzzy_score(std::string_view query, std::string_view candidate);

// Indices of the best `limit` matches, best first (ties: shorter, then earlier). An empty query
// keeps the original order.
[[nodiscard]] std::vector<std::size_t>
fuzzy_filter(std::string_view query, std::span<const std::string> items, std::size_t limit);

enum class FormState : std::uint8_t {
    open,
    done,
    cancelled,
};

class Picker {
public:
    // `numbered`: rows show 1…9 and a digit picks that row at once (`/resume`).
    Picker(std::string title, std::vector<std::string> items, bool numbered = false);

    FormState key(const Key& key);

    // True for a key that does something (an arrow, a row digit, Enter, Esc, Ctrl-C/D): only
    // those mark the form touched and restart the idle deadline of `run_picks`.
    [[nodiscard]] static bool acts(const Key& key) noexcept;

    [[nodiscard]] std::optional<std::size_t> picked() const noexcept { return picked_; }

    [[nodiscard]] const std::string& query() const noexcept { return query_; }

    [[nodiscard]] std::span<const std::size_t> matches() const noexcept { return matches_; }

    [[nodiscard]] std::vector<std::string>
    render(std::size_t width, std::size_t max_rows, const Style& style) const;

private:
    void refilter();

    std::string title_;
    std::vector<std::string> items_;
    bool numbered_;
    std::string query_;
    std::vector<std::size_t> matches_;
    std::size_t cursor_ = 0;
    std::optional<std::size_t> picked_;
};

// One question asked before a run starts; options[0] is the recommended default.
// `{}` keeps GCC's -Wmissing-field-initializers quiet for designated initializers that
// leave fields out; clang-tidy calls it redundant.
// NOLINTBEGIN(readability-redundant-member-init)
struct Pick {
    std::string question{};
    std::vector<std::string> options{};
    std::size_t chosen = 0;
};

// NOLINTEND(readability-redundant-member-init)

class PicksForm {
public:
    explicit PicksForm(std::vector<Pick> picks);

    // ←/→ change the current row's answer, ↑/↓ or 1–9 move between rows, Enter or Esc accept
    // everything as shown, Ctrl-C cancels.
    FormState key(const Key& key);

    // True for a key that does something (an arrow, a row digit, Enter, Esc, Ctrl-C/D): only
    // those mark the form touched and restart the idle deadline of `run_picks`.
    [[nodiscard]] static bool acts(const Key& key) noexcept;

    [[nodiscard]] const std::vector<Pick>& picks() const noexcept { return picks_; }

    [[nodiscard]] bool touched() const noexcept { return touched_; }

    // `accept_in`: the countdown to the automatic accept, shown as `defaults in N s` while
    // untouched and `accepting in N s` after a key acted; nullopt shows none.
    [[nodiscard]] std::vector<std::string> render(std::size_t width,
                                                  std::optional<std::chrono::seconds> accept_in,
                                                  const Style& style) const;

private:
    std::vector<Pick> picks_;
    std::size_t row_ = 0;
    bool touched_ = false;
};

// A `/resume` row: `1  12 min ago  /feature backups   stopped: Esc · 2/5 done · PRs 1/3 · 1.2M
// tok`.
// NOLINTBEGIN(readability-redundant-member-init)
struct SessionSummary {
    std::chrono::seconds age{};
    std::string title{};
    std::string status{}; // done · stopped: Esc · failed
    int done = 0;
    int total = 0;
    int prs_merged = 0;
    int prs_planned = 0;
    std::uint64_t tokens = 0;
    std::string note{}; // `PR #88 merged`, `plan 2026/12/14/102-pricing-page`
};

// NOLINTEND(readability-redundant-member-init)

[[nodiscard]] std::vector<std::string> resume_rows(std::span<const SessionSummary> sessions,
                                                   std::size_t width);

// One model a profile can serve; `/model` walks profile → provider → model.
// NOLINTBEGIN(readability-redundant-member-init)
struct ModelChoice {
    std::string profile{};
    std::string provider{};
    std::string model{};
};

// NOLINTEND(readability-redundant-member-init)

// Distinct values at `level` (0 profile, 1 provider, 2 model) among choices matching the picks
// made at the levels before it, in first-seen order.
[[nodiscard]] std::vector<std::string> level_options(std::span<const ModelChoice> choices,
                                                     std::size_t level,
                                                     std::string_view profile,
                                                     std::string_view provider);

// Runs `picker` in the screen's frame rows until it finishes. Esc → Code::cancelled.
[[nodiscard]] std::expected<std::size_t, Error>
run_picker(Screen& screen, KeySource& keys, Picker& picker, const Style& style);

// `/model`: profile → provider → model; a level with one option is skipped.
[[nodiscard]] std::expected<ModelChoice, Error> run_model_picker(Screen& screen,
                                                                 KeySource& keys,
                                                                 std::span<const ModelChoice> all,
                                                                 const Style& style);

using Clock = std::function<std::chrono::steady_clock::time_point()>;

// Shows the up-front picks; untouched for `timeout` → the defaults, and `timeout` idle after the
// last key that acted → the picks as shown, so the wait always ends. Returns the chosen index per
// pick. Ctrl-C → Code::cancelled.
[[nodiscard]] std::expected<std::vector<std::size_t>, Error> run_picks(
    Screen& screen,
    KeySource& keys,
    PicksForm& form,
    const Style& style,
    std::chrono::seconds timeout = std::chrono::seconds{60},
    const Clock& now = [] { return std::chrono::steady_clock::now(); });

} // namespace lol::ui
