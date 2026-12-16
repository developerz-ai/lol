#pragma once

#include "lol/simd/simd.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {

inline constexpr std::string_view kRedacted = "«redacted»";

// Configured values shorter than this are not treated as secrets: no real API key is that short,
// and a short value ("x", a placeholder) would redact every occurrence of it in all output.
inline constexpr std::size_t kMinSecretLength = 8;

// Replaces secrets with «redacted»: every configured key value of kMinSecretLength or more
// (exact, anywhere) and common key shapes (`sk-…`, `sk-ant-…`, `mar_live_…`,
// `ghp_…`/`gho_…`/`ghu_…`/`ghs_…`/`ghr_…`, `github_pat_…`, PEM private key blocks). One
// Aho–Corasick pass over the text for all of them: O(text) whatever the number of keys (16 § Key
// scrubber). Logs, lol.db writes, display and
// `--json` all pass through it. Immutable after construction, so one instance is shared by threads.
class Scrubber {
public:
    explicit Scrubber(std::span<const std::string> secrets);

    [[nodiscard]] std::string scrub(std::string_view text) const { return scrub(text, '\0'); }

    struct Span {
        std::size_t begin;
        std::size_t end;
    };

    struct Found {
        std::vector<Span> spans;   // sorted, merged
        bool open = false;         // a key shape or PEM header may continue past the end ...
        std::size_t open_from = 0; // ... from here
        bool pem_open = false;     // a PEM private key body runs past the end ...
        std::size_t pem_from = 0;  // ... from its header here
    };

    // The secret spans in `text`. `before` is the byte preceding it (a stream's last emitted
    // byte; '\0' at the start): a key shape only starts a word.
    [[nodiscard]] Found find(std::string_view text, char before = '\0') const;

    [[nodiscard]] std::string scrub(std::string_view text, char before) const;

    // The length of the longest suffix of `text` that a configured literal starts with: bytes a
    // stream must not emit before dropping what follows unseen.
    [[nodiscard]] std::size_t literal_prefix(std::string_view text) const;

    // Bytes a stream must hold back so a literal or a shape prefix split across chunks is caught.
    [[nodiscard]] std::size_t longest_pattern() const { return longest_; }

    // Whether both redact the same: the automaton holds everything the secrets decide.
    bool operator==(const Scrubber& other) const {
        return nodes_ == other.nodes_ && patterns_ == other.patterns_;
    }

private:
    enum class Kind : std::uint8_t { literal, shape, pem };

    struct Pattern {
        std::size_t length;
        Kind kind;
        std::size_t min_tail; // shapes: chars of [A-Za-z0-9_-] after the prefix
        bool mixed;           // shapes: the tail must hold a digit and a letter

        bool operator==(const Pattern&) const = default;
    };

    struct Node {
        std::vector<std::pair<unsigned char, std::uint32_t>> next; // sorted by byte
        std::uint32_t fail = 0;
        std::size_t longest_literal = 0;     // longest literal ending here (self or fail chain)
        std::vector<std::uint32_t> specials; // shape and PEM patterns ending exactly here
        std::uint32_t special_link = 0;      // nearest node (self or fail chain) with specials
        std::uint32_t depth = 0;             // bytes from the root
        bool starts_literal = false;         // some configured literal starts with this node's text

        bool operator==(const Node&) const = default;
    };

    void add(std::string_view text, Pattern pattern);
    void link();
    [[nodiscard]] std::uint32_t child(std::uint32_t node, unsigned char byte) const;
    [[nodiscard]] std::uint32_t step(std::uint32_t node, unsigned char byte) const;

    std::vector<Node> nodes_;
    std::vector<Pattern> patterns_;
    // Where a pattern may start (16 § SIMD): the automaton skips straight there from its root.
    simd::MultiLiteral starts_;
    std::size_t longest_ = 0;
};

// Scrubs a stream of chunks (SSE text deltas, log lines): holds back just enough tail to catch a
// secret split across chunks. Once a PEM private key header is seen, the body is dropped until its
// END line, however long, so no key byte is ever held or emitted. finish() flushes the rest.
class ScrubStream {
public:
    explicit ScrubStream(const Scrubber& scrubber) : scrubber_{&scrubber} {}

    [[nodiscard]] std::string push(std::string_view chunk);
    [[nodiscard]] std::string finish();

private:
    enum class Mode : std::uint8_t { text, pem_body, key_tail };

    [[nodiscard]] std::string drain(bool final);
    // Where to start redacting when pending_[at, …) is dropped unseen: before any partial
    // configured key that runs into it, and never inside a span.
    [[nodiscard]] std::size_t unseen_from(const Scrubber::Found& found, std::size_t at) const;
    // Emits pending_[0, n) scrubbed and drops it.
    void emit(std::size_t n, std::string& out);

    const Scrubber* scrubber_;
    std::string pending_;
    char before_ = '\0'; // the last byte emitted
    Mode mode_ = Mode::text;
};

} // namespace lol::config
