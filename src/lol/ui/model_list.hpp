#pragma once

#include "lol/ui/style.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The models `/model` lists, of one source or of all: in blocks, by who serves them and how that is
// paid, families together, the best first; and the search over them. Pure: what is typed in, rows
// out (docs/idea/10-ui.md § The model list).
namespace lol::ui {

// One model a profile can serve.
// NOLINTBEGIN(readability-redundant-member-init)
struct ModelChoice {
    std::string profile{};
    std::string provider{};
    std::string model{};
    // Whose accounts serve it: `openai-oauth`; of a provider that is no gateway, its own name.
    std::string source{};
    std::string name{};               // what `source` is called (source_name()); empty: as it is
    std::string billing{};            // `subscription`, `metered`, `free`
    std::string family{};             // `glm`
    std::uint64_t context = 0;        // in tokens; 0 = unknown
    std::optional<double> price_in{}; // USD per million tokens, as metered
    std::optional<double> price_out{};
    std::optional<double> intel{}; // Epoch's capability index
    bool current = false;          // in use now
};

// What a million tokens in and out cost: `$3 / $15`, `sub ($1.25 / $10)`, `free`; empty: nobody
// says.
[[nodiscard]] std::string price_text(const ModelChoice& m);

// How one source stands, for its row and the heading of its block.
struct Source {
    std::string profile{};
    std::string provider{}; // lol's name of the gateway it is behind
    std::string id{};
    std::string name{};    // as ModelChoice::name
    std::string billing{}; // of its blocks the one that shows the state; without it all do
    std::string state{};   // source_state()
    bool idle = false;     // none of its accounts serves now; `state` says why
    bool cut_off = false;  // it gave no list of its models; `state` says why, `fix` what cures it
    std::string fix{};
};

// NOLINTEND(readability-redundant-member-init)

// The version numbers in a model's id, to compare: `glm-5.4` → 5, 4. Sizes (`120b`, `32k`) and
// dates are none.
[[nodiscard]] std::vector<int> model_version(std::string_view model_id);

class ModelList {
public:
    ModelList(std::span<const ModelChoice> models, std::span<const Source> sources);

    // The rows a query leaves, as indices into the models given, in the order they show.
    struct Found {
        std::vector<std::size_t> rows{};
        std::size_t marked = 0; // in `rows`
        bool searched = false;  // else a block with many models shows only its best
    };

    // Nothing typed: every block, its best models, the one in use marked. Else every word must
    // match, in any order, the best match first and marked: a word may start a part of the id, the
    // family, the source's id or name, or of several profiles the profile's (`opus`, `6.3`,
    // `glm5.4`), stand inside one, or have one slip in it
    // (`cladue`), and else be scattered over the id; the worse kinds only when nothing matches
    // better. `sub`, `api`, `free` and `cheap` filter. Then the more capable, then the newer.
    [[nodiscard]] Found find(std::string_view query) const;

    // `head` (the title and what is typed), then at most `max_rows` rows around the marked one,
    // under the heading of its block.
    [[nodiscard]] std::vector<std::string> render(std::string head,
                                                  const Found& found,
                                                  std::size_t width,
                                                  std::size_t max_rows,
                                                  const Style& style) const;

private:
    // A name as it is searched: in lower case and without its separators, and what each character
    // of it is there.
    struct Spelled {
        enum class At : std::uint8_t {
            start,  // of a part: after a separator, or a number after letters
            number, // goes on in a number
            inside,
        };
        std::string text{};
        std::vector<At> at{}; // beside `text`
    };

    struct Entry {
        std::string id{}; // as it shows, like the cells after it
        std::string family{};
        std::string context{};
        std::string price{};
        std::string intel{};
        std::optional<double> score{}; // the index itself
        std::vector<int> version{};
        std::vector<Spelled> names{};    // the id first, then its family, its source, …
        std::vector<std::string> tags{}; // `subscription`, `api`, `free`, `cheap`
        std::string bare{};              // the id without its vendor, spelled
        std::size_t block = 0;
        std::size_t place = 0; // in the whole list
        bool current = false;
    };

    struct Block {
        std::string name{}; // `API · OpenRouter`, of several profiles `work · API · OpenRouter`
        std::string state{};
        std::size_t size = 0;
    };

    // The columns after the mark; 0 = left out.
    struct Columns {
        std::size_t family = 0;
        std::size_t id = 0;
        std::size_t context = 0;
        std::size_t price = 0;
        std::size_t intel = 0;
    };

    struct Word;
    enum class Fit : std::uint8_t;

    [[nodiscard]] static Spelled spell(std::string_view name);
    [[nodiscard]] static std::vector<Word> words_of(std::string_view query);
    [[nodiscard]] static Entry entry_of(const ModelChoice& model);
    [[nodiscard]] static Fit fit(const Word& word, const Entry& entry, Fit least);

    [[nodiscard]] bool newer(std::size_t a, std::size_t b) const;
    void sort_family(std::vector<std::size_t>& family) const;
    void add_block(std::span<const std::size_t> members);
    [[nodiscard]] std::vector<std::size_t> matches(std::span<const Word> words, Fit least) const;
    [[nodiscard]] Columns columns(std::span<const std::size_t> rows, std::size_t width) const;
    [[nodiscard]] static std::string row(const Entry& entry,
                                         const Columns& cols,
                                         bool names_family,
                                         bool marked,
                                         const Style& style);

    std::vector<Entry> entries_; // as given
    std::vector<Block> blocks_;
    std::vector<std::size_t> best_; // what shows while nothing is typed
    std::size_t placed_ = 0;        // entries that have their place
};

} // namespace lol::ui
