#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// Apart from scrub.hpp: what starts a program returns one of these, and most of lol includes that.
namespace lol::config {

class Scrubber;

// As Said::number_behind(), of any text.
[[nodiscard]] std::optional<std::int64_t> number_behind(std::string_view text,
                                                        std::string_view phrase);

// What a program said, for whoever asks why it failed. A phrase that lol knows is looked for in the
// words as they came, since a configured key may be a part of it; what is shown has a mark for each
// key, and the words themselves are handed to nobody.
class Said {
public:
    Said() = default;

    // Of `words` the last `max` bytes: what came before is not why it failed. Any line of what is
    // shown may be picked. `known`: whose keys, as they are now; null: the key shapes alone.
    Said(std::string words, std::size_t max, const Scrubber* known);

    // Words that stand in lol's source: no key is in them.
    template <std::size_t N>
    Said(const char (&words)[N]) // NOLINT(google-explicit-constructor,*-avoid-c-arrays)
        : words_(words), shown_(words) {}

    template <std::size_t N>
    Said(char (&buffer)[N]) = delete; // NOLINT(google-explicit-constructor,*-avoid-c-arrays)

    [[nodiscard]] bool contains(std::string_view phrase) const { return words_.contains(phrase); }

    // The number that the first of these phrases has behind it, blanks between them or not.
    [[nodiscard]] std::optional<std::int64_t> number_behind(std::string_view phrase) const;

    [[nodiscard]] const std::string& shown() const { return shown_; }

    // For a phrase that may stand there in capitals, too: all of it in small letters.
    [[nodiscard]] Said lower() const;

    // Something of lol's own behind it.
    void add(std::string_view own);

private:
    std::string words_;
    std::string shown_;
};

} // namespace lol::config
