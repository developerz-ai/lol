#pragma once

#include "lol/ui/error.hpp"
#include "lol/ui/keys.hpp"
#include "lol/ui/model_list.hpp"
#include "lol/ui/screen.hpp"
#include "lol/ui/source_list.hpp"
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

// The one screen lol drives itself: the pickers (`/model`, `/resume`), pure state machines (keys
// in, rows out) plus a small loop that runs one on a Screen with a KeySource.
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

// What typing finds of a row besides what it shows.
struct Beyond {
    std::string whole; // what the row has room for the start of
    std::string said;  // found word for word alone: in a long text any letters follow each other
};

class Picker {
public:
    // `numbered`: rows show 1…9 and a digit picks that row at once (`/resume`). `beyond`: one for
    // each item, or none. Rows that have the words as typed come first, then those that `said`
    // them, then what fuzzy_score finds; equal ones stay in their order.
    Picker(std::string title,
           std::vector<std::string> items,
           bool numbered = false,
           std::vector<Beyond> beyond = {});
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
    std::vector<Beyond> beyond_;      // `whole` with the item before it, `said` in small letters
    std::optional<ModelList> models_; // in place of `items_`
    bool numbered_ = false;
    std::string query_;
    ModelList::Found found_; // what of them shows, and where the mark is
    std::optional<std::size_t> picked_;
};

// `/model`: whose accounts there are; Enter opens the models of the marked one, and Esc there comes
// back. What is typed on the first level is looked for in every model of every profile, until it
// is deleted again. With one source in all, its models at once.
class ModelPicker {
public:
    ModelPicker(std::vector<ModelChoice> models, std::vector<Source> sources);

    FormState key(const Key& key);

    // No model, and no source that says why.
    [[nodiscard]] bool empty() const noexcept { return sources_.rows().empty(); }

    // Which of the models given.
    [[nodiscard]] std::optional<std::size_t> picked() const noexcept { return picked_; }

    [[nodiscard]] std::size_t most_rows(std::size_t screen_rows) const noexcept;

    [[nodiscard]] std::vector<std::string>
    render(std::size_t width, std::size_t max_rows, const Style& style) const;

private:
    void open_marked();
    FormState key_in(Picker& models, const Key& key); // `*open_`

    std::vector<ModelChoice> models_;
    std::vector<Source> states_;
    SourceList sources_;
    std::size_t marked_; // in sources_
    bool searches_ = false;
    std::optional<Picker> open_; // the models of the marked source; while `searches_`, of all
    std::optional<std::size_t> picked_;
};

// A `/resume` row: `1  12 min ago  /feature backups   stopped · 7/12 · 1.2M tok · PRs 2/3 ·
// 101-backups`. What is 0 or empty is not said.
// `{}` keeps GCC's -Wmissing-field-initializers quiet for designated initializers that
// leave fields out; clang-tidy calls it redundant.
// NOLINTBEGIN(readability-redundant-member-init)
struct SessionSummary {
    std::chrono::seconds age{};
    std::string title{};
    std::string status{}; // done · stopped: Esc · failed
    std::uint64_t tokens = 0;
    int done = 0; // of its todo list; what was dropped is no part of `total`
    int total = 0;
    int prs_merged = 0;
    int prs_opened = 0;
    std::string plan{}; // the name of its plan's directory
};

// NOLINTEND(readability-redundant-member-init)

// The rows for a Picker of that many columns, each whole in it. The titles have 30 columns, and
// what the widest row leaves of a wide one. In a narrow one the plan's name goes first, then the
// end of the titles, down to 20 columns, then row by row the PRs, the tokens and, in one of about
// 50 columns, the progress; the end of a long reason goes before that. The start of the state and
// of the title stay.
[[nodiscard]] std::vector<std::string> resume_rows(std::span<const SessionSummary> sessions,
                                                   std::size_t width);

// Runs `picker` in the screen's frame rows until it finishes. Esc → Code::cancelled.
[[nodiscard]] std::expected<std::size_t, Error>
run_picker(Screen& screen, KeySource& keys, Picker& picker, const Style& style);

// `/model` over `all`, with how each of `sources` stands. Esc on the first level →
// Code::cancelled.
[[nodiscard]] std::expected<ModelChoice, Error> run_model_picker(Screen& screen,
                                                                 KeySource& keys,
                                                                 std::span<const ModelChoice> all,
                                                                 std::span<const Source> sources,
                                                                 const Style& style);

} // namespace lol::ui
