#pragma once

// The keys in a file, for the tools that must not show a part of one, nor lose one: `read`, `write`
// and `edit` (16 § Key scrubber).

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {
class Scrubber;
} // namespace lol::config

namespace lol::tools {

class MappedFile;

// A key, by its bytes in the file.
struct KeySpan {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    // It goes over a line break. `read` takes it out: behind the numbers of its lines nobody knows
    // it any more.
    bool broken = false;
};

// What the scrubber takes out of a text or a mapped file by the rule of a cut, and each header of a
// private key that is only named. Looked for where somebody asks, a window at a time: the cost is
// that of the places and not of the file, and the keys of one window are all that is held.
class Keys {
public:
    // `known`: whose keys; null: the key shapes alone. `ahead`: how much behind a place is searched
    // with it, besides as much as a key can be long on both sides.
    Keys(std::string_view text, const config::Scrubber* known, std::size_t ahead);
    Keys(const MappedFile& file, const config::Scrubber* known, std::size_t ahead);

    static constexpr std::uint64_t kEnd = ~std::uint64_t{0};
    // The first one with a byte in [from, to).
    [[nodiscard]] std::expected<std::optional<KeySpan>, std::string> next(std::uint64_t from,
                                                                          std::uint64_t to);

private:
    [[nodiscard]] std::expected<void, std::string> search(std::uint64_t from);

    const MappedFile* file_ = nullptr;
    std::string_view text_; // without a file
    std::uint64_t size_;
    const config::Scrubber* known_;
    std::size_t ahead_;
    std::uint64_t from_ = 0; // found_ has every key with a byte in [from_, until_)
    std::uint64_t until_ = 0;
    std::vector<KeySpan> found_; // in order, none with a byte of another
};

} // namespace lol::tools
