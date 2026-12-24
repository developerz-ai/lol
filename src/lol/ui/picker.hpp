#pragma once

#include "lol/ui/error.hpp"
#include "lol/ui/keys.hpp"
#include "lol/ui/model_list.hpp"
#include "lol/ui/screen.hpp"
#include "lol/ui/style.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The one screen lol drives itself: the fuzzy picker (`/model`, `/resume`), a pure state machine
// (keys in, rows out) plus a small loop that runs it on a Screen with a KeySource.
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
    // Models in blocks, searched as people type them.
    Picker(std::string title, ModelList models);

    FormState key(const Key& key);

    [[nodiscard]] std::optional<std::size_t> picked() const noexcept { return picked_; }

    [[nodiscard]] const std::string& query() const noexcept { return query_; }

    [[nodiscard]] std::span<const std::size_t> matches() const noexcept { return found_.rows; }

    // The most rows its list takes on a screen of so many.
    [[nodiscard]] std::size_t most_rows(std::size_t screen_rows) const noexcept;

    [[nodiscard]] std::vector<std::string>
    render(std::size_t width, std::size_t max_rows, const Style& style) const;

private:
    void refilter();

    std::string title_;
    std::vector<std::string> items_;
    std::optional<ModelList> models_; // in place of `items_`
    bool numbered_ = false;
    std::string query_;
    ModelList::Found found_; // what of them shows, and where the mark is
    std::optional<std::size_t> picked_;
};

// A `/resume` row: `1  12 min ago  /feature backups   stopped · 1.2M tok`.
// `{}` keeps GCC's -Wmissing-field-initializers quiet for designated initializers that
// leave fields out; clang-tidy calls it redundant.
// NOLINTBEGIN(readability-redundant-member-init)
struct SessionSummary {
    std::chrono::seconds age{};
    std::string title{};
    std::string status{}; // done · stopped: Esc · failed
    std::uint64_t tokens = 0;
};

// NOLINTEND(readability-redundant-member-init)

[[nodiscard]] std::vector<std::string> resume_rows(std::span<const SessionSummary> sessions,
                                                   std::size_t width);

// Distinct values at `level` (0 profile, 1 provider, 2 model) among choices matching the picks
// made at the levels before it, in first-seen order.
[[nodiscard]] std::vector<std::string> level_options(std::span<const ModelChoice> choices,
                                                     std::size_t level,
                                                     std::string_view profile,
                                                     std::string_view provider);

// Runs `picker` in the screen's frame rows until it finishes. Esc → Code::cancelled.
[[nodiscard]] std::expected<std::size_t, Error>
run_picker(Screen& screen, KeySource& keys, Picker& picker, const Style& style);

// `/model`: profile → provider → model; a level with one option is skipped. The models of a
// provider that says whose they are show in blocks, under how each of `sources` stands.
[[nodiscard]] std::expected<ModelChoice, Error> run_model_picker(Screen& screen,
                                                                 KeySource& keys,
                                                                 std::span<const ModelChoice> all,
                                                                 std::span<const Source> sources,
                                                                 const Style& style);

} // namespace lol::ui
