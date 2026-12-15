#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {

inline constexpr std::string_view kRedacted = "«redacted»";

// Replaces secrets with «redacted»: every configured key value (exact, anywhere) and common key
// shapes (`sk-…`, `sk-ant-…`, `mar_live_…`, `ghp_…`/`gho_…`/`ghu_…`/`ghs_…`/`ghr_…`,
// `github_pat_…`, PEM private key blocks). One Aho–Corasick pass over the text for all of them:
// O(text) whatever the number of keys (16 § Key scrubber). Logs, lol.db writes, display and
// `--json` all pass through it. Immutable after construction, so one instance is shared by threads.
class Scrubber {
public:
    explicit Scrubber(std::span<const std::string> secrets);

    [[nodiscard]] std::string scrub(std::string_view text) const;

    struct Span {
        std::size_t begin;
        std::size_t end;
    };

    struct Found {
        std::vector<Span> spans;   // sorted, merged
        std::size_t open_from = 0; // a shape or PEM block may continue past the end from here
        bool open = false;
    };

    // The secret spans in `text`. Used by scrub() and ScrubStream.
    [[nodiscard]] Found find(std::string_view text) const;

    // Bytes a stream must hold back so a secret split across chunks is still caught.
    [[nodiscard]] std::size_t longest_pattern() const { return longest_; }

private:
    enum class Kind : std::uint8_t { literal, shape, pem };

    struct Pattern {
        std::size_t length;
        Kind kind;
        std::size_t min_tail; // shapes: chars of [A-Za-z0-9_-] after the prefix
    };

    struct Node {
        std::vector<std::pair<unsigned char, std::uint32_t>> next; // sorted by byte
        std::uint32_t fail = 0;
        std::uint32_t output = 0;        // nearest node (self or by fail links) ending a pattern
        std::vector<std::uint32_t> ends; // patterns ending exactly here
    };

    void add(std::string_view text, Pattern pattern);
    void link();
    [[nodiscard]] std::uint32_t child(std::uint32_t node, unsigned char byte) const;
    [[nodiscard]] std::uint32_t step(std::uint32_t node, unsigned char byte) const;

    std::vector<Node> nodes_;
    std::vector<Pattern> patterns_;
    std::size_t longest_ = 0;
};

// Scrubs a stream of chunks (SSE text deltas, log lines): holds back just enough tail to catch a
// secret split across chunks. finish() flushes the rest.
class ScrubStream {
public:
    explicit ScrubStream(const Scrubber& scrubber) : scrubber_{&scrubber} {}

    [[nodiscard]] std::string push(std::string_view chunk);
    [[nodiscard]] std::string finish();

private:
    [[nodiscard]] std::string drain(bool final);

    const Scrubber* scrubber_;
    std::string pending_;
};

} // namespace lol::config
