#pragma once

#include "lol/simd/simd.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {

inline constexpr std::string_view kRedacted = "«redacted»";
// Scrubber::scrub_bodies() puts it where a text only names the header of a private key.
inline constexpr std::string_view kHeaderNamed = "«the header of a private key»";

// Configured values shorter than this are not treated as secrets: no real API key is that short,
// and a short value ("x", a placeholder) would redact every occurrence of it in all output.
inline constexpr std::size_t kMinSecretLength = 8;

// A key shape: a prefix that starts a word, then at least `min_tail` of [A-Za-z0-9_-]. The one
// table of them: the scrubber redacts each, and the guards refuse each in a commit or PR text.
struct KeyShape {
    std::string_view kind;   // what a refusal names: "Stripe secret key"
    std::string_view prefix; // where a longer prefix also matches, the longer names the kind
    std::size_t min_tail;
    bool mixed; // random keys of this kind always mix digits and letters
};

inline constexpr std::array kKeyShapes{
    // The digit+letter rule spares prose like "sk-learn-is-a-python-library-name".
    KeyShape{.kind = "Anthropic API key", .prefix = "sk-ant-", .min_tail = 20, .mixed = true},
    KeyShape{.kind = "OpenRouter API key", .prefix = "sk-or-", .min_tail = 20, .mixed = true},
    KeyShape{.kind = "OpenAI-style API key", .prefix = "sk-", .min_tail = 16, .mixed = true},
    KeyShape{.kind = "live API key", .prefix = "mar_live_", .min_tail = 8, .mixed = true},
    // GitHub: personal, OAuth, user, server, refresh tokens are 36 random alphanumerics.
    KeyShape{.kind = "GitHub token", .prefix = "ghp_", .min_tail = 36, .mixed = false},
    KeyShape{.kind = "GitHub token", .prefix = "gho_", .min_tail = 36, .mixed = false},
    KeyShape{.kind = "GitHub token", .prefix = "ghu_", .min_tail = 36, .mixed = false},
    KeyShape{.kind = "GitHub token", .prefix = "ghs_", .min_tail = 36, .mixed = false},
    KeyShape{.kind = "GitHub token", .prefix = "ghr_", .min_tail = 36, .mixed = false},
    KeyShape{.kind = "GitHub token", .prefix = "github_pat_", .min_tail = 22, .mixed = false},
    KeyShape{.kind = "GitLab token", .prefix = "glpat-", .min_tail = 20, .mixed = false},
    KeyShape{.kind = "npm token", .prefix = "npm_", .min_tail = 36, .mixed = true},
    KeyShape{.kind = "Stripe secret key", .prefix = "sk_live_", .min_tail = 24, .mixed = true},
    KeyShape{.kind = "Stripe secret key", .prefix = "rk_live_", .min_tail = 24, .mixed = true},
    KeyShape{.kind = "Google API key", .prefix = "AIza", .min_tail = 35, .mixed = true},
    KeyShape{.kind = "AWS access key id", .prefix = "AKIA", .min_tail = 16, .mixed = true},
    KeyShape{.kind = "Slack token", .prefix = "xoxb-", .min_tail = 10, .mixed = true},
    KeyShape{.kind = "Slack token", .prefix = "xoxa-", .min_tail = 10, .mixed = true},
    KeyShape{.kind = "Slack token", .prefix = "xoxp-", .min_tail = 10, .mixed = true},
    KeyShape{.kind = "Slack token", .prefix = "xoxr-", .min_tail = 10, .mixed = true},
    KeyShape{.kind = "Slack token", .prefix = "xoxs-", .min_tail = 10, .mixed = true},
};

// The byte that a key right behind `text` follows: its last one, or a break where that ends one as
// JSON and source write it (`\n`, `\\n`). `before`: the same for `text` itself. A key shape starts
// a word, so one is none behind a letter, a digit or `_`.
[[nodiscard]] char last_before(std::string_view text, char before = '\0');

// A query parameter that signs a URL: whoever has the URL has what it opens, until it expires. Its
// value is redacted, the rest of the URL stays readable. Matched only after `?`, `&`, `&amp;` or
// JSON's `\u0026`, so prose, code and headers never match; the value is at least `min_value` of
// [A-Za-z0-9_-] and % + / = . ~, with a digit and a letter, or 64 hex digits. The guards do not
// refuse them: a fixture may hold an expired one.
struct SignedParam {
    std::string_view text; // up to the value's fixed start: redaction begins after the `=`
    std::size_t min_value; // counted after `text`
};

inline constexpr std::array kSignedParams{
    SignedParam{.text = "X-Amz-Signature=", .min_value = 64}, // S3 and what speaks it (R2, MinIO)
    SignedParam{.text = "x-amz-signature=", .min_value = 64},
    SignedParam{.text = "X-Amz-Security-Token=", .min_value = 40},
    SignedParam{.text = "X-Goog-Signature=", .min_value = 64}, // Google Cloud Storage
    SignedParam{.text = "Signature=", .min_value = 26},        // S3's v2, CloudFront, older Google
    SignedParam{.text = "sig=", .min_value = 40}, // Azure SAS: GitHub Actions logs, artifacts
    SignedParam{.text = "jwt=", .min_value = 40}, // GitHub's private images
    SignedParam{.text = "token=GHSAT0", .min_value = 20}, // raw files of private GitHub repos
};

// Replaces secrets with «redacted»: every configured key value of kMinSecretLength or more
// (exact but for the `\r` of a line end, anywhere), the key shapes of kKeyShapes, the signatures of
// kSignedParams and PEM private key blocks. One Aho–Corasick pass over the text for all of them:
// O(text) whatever the number of keys (16 § Key scrubber). Logs, lol.db writes, display and
// `--json` all pass through it. Immutable after construction, so one instance is shared by threads.
class Scrubber {
public:
    // `shortest`: a secret of fewer bytes is none, as it would hit common words.
    explicit Scrubber(std::span<const std::string> secrets,
                      std::size_t shortest = kMinSecretLength);

    [[nodiscard]] std::string scrub(std::string_view text) const { return scrub(text, '\0'); }

    struct Span {
        std::size_t begin;
        std::size_t end;
        std::size_t from = 0; // where its match starts, before `begin` when a part stays readable:
                              // a parameter's name, the raw string that a PEM header stands in
        bool guess = false;   // find_lines(): the end of a line of what may be a private key, whose
                              // header stands at `from`, with each key that shares letters with it
    };

    // The first or the last lines of a text, with their marks, and where that is cut for them.
    struct Lines {
        std::string text;
        std::size_t cut = 0;
    };

    struct Found {
        std::vector<Span> spans;   // sorted, merged
        bool open = false;         // a key shape or PEM header may continue past the end ...
        std::size_t open_from = 0; // ... from here
        bool pem_open = false;     // a PEM private key body runs past the end ...
        std::size_t pem_from = 0;  // ... from its header here
        std::vector<Span> named;   // headers with no key behind them; find() has none

        // `cut`, or where the first of the spans starts that it would go through, and the last one
        // ends. One may start inside the one before it: a key that ends in a parameter's name.
        [[nodiscard]] std::size_t in_front(std::size_t cut) const;
        [[nodiscard]] std::size_t behind(std::size_t cut) const;
        // text[from, to) with a mark, none longer than what was there, for each guess whose header
        // stands in front of `before`, and for what starts within such a mark.
        [[nodiscard]] std::string
        marked(std::string_view text, std::size_t from, std::size_t to, std::size_t before) const;
        // What others know of the same text, too: spans that share bytes become one. To be done
        // before a mark is put in, as that of one key breaks up another it is a part of.
        void add(std::vector<Span> more);
    };

    // The secret spans in `text`. `before` is the byte preceding it (a stream's last emitted
    // byte; '\0' at the start), and '\n' where an escaped break does: a key shape only starts a
    // word, and one starts behind the `n` of `\n`, too.
    [[nodiscard]] Found find(std::string_view text, char before = '\0') const;

    [[nodiscard]] std::string scrub(std::string_view text, char before) const;

    // text[from, …) with a mark for each of the spans, or for as much of it as is there.
    [[nodiscard]] static std::string
    without(std::string_view text, const Found& found, std::size_t from = 0);

    // As scrub(), for a text whose end someone needs: a private key without its END line is taken
    // as far as what follows its header looks like one, the rule of a cut, and not with all the
    // rest of the text. A header with no key behind it becomes kHeaderNamed: scrubbed once more as
    // a part of a longer text, it would reach into what comes behind this one there.
    [[nodiscard]] std::string scrub_bodies(std::string_view text) const;

    // What scrub_bodies() takes out of `text`.
    [[nodiscard]] Found find_bodies(std::string_view text) const;

    // As those two, for whoever shows single lines, where one that tells of a failure must not be
    // lost to a guess. A private key is certain with an END line and its structure or its letters
    // in front of that. Without, all there is behind a header may be names that are as mixed as a
    // key (`TestParsePKCS8PrivateKey`): of that only the base64 goes that a line ends with.
    [[nodiscard]] std::string scrub_lines(std::string_view text) const;
    [[nodiscard]] Found find_lines(std::string_view text) const;

    // Where to cut `text` instead of at `at`, so that the cut goes through no secret: before the
    // one it would go through, or behind it. Only longest_secret() bytes on either side are read.
    // `more`: `text` is itself the start of a longer one, so a secret may run past its end.
    // A signed parameter is one with its name: what starts at its value has nothing that says what
    // it is. So is a private key in raw strings of C++ with the start of the first: R"name(. A
    // private key without its END line, which has the header's label, stands before the next header
    // with it and is no further on than a key is long, counts as far as what follows its header
    // looks like one: a page that names the header, as `grep` prints it, keeps its cut.
    [[nodiscard]] std::size_t
    cut_before(std::string_view text, std::size_t at, bool more = false) const;
    [[nodiscard]] std::size_t cut_behind(std::string_view text, std::size_t at) const;
    // The same by find_lines(): between two lines a cut goes through a guess, and within one it
    // moves to its start. What the part does not know by itself any more is marked: behind the cut
    // all ends of the guess's lines, as the header that says so is in front of it, and there the
    // last ones, which only what came behind them told from names.
    [[nodiscard]] Lines lines_before(std::string_view text, std::size_t at) const;
    [[nodiscard]] Lines lines_behind(std::string_view text, std::size_t at) const;

    // The length of the longest suffix of `text` that a configured literal starts with: bytes a
    // stream must not emit before dropping what follows unseen.
    [[nodiscard]] std::size_t literal_prefix(std::string_view text) const;

    // Does `text` hold a configured key value, whole? (A shape is no configured key.)
    [[nodiscard]] bool holds_literal(std::string_view text) const;

    // Bytes a stream must hold back so a literal or a shape prefix split across chunks is caught.
    [[nodiscard]] std::size_t longest_pattern() const { return longest_; }

    // The length of the longest configured key that goes over several lines; 0: none does.
    [[nodiscard]] std::size_t over_lines() const { return over_lines_; }

    // Whether both redact the same: the automaton holds everything the secrets decide.
    bool operator==(const Scrubber& other) const {
        return nodes_ == other.nodes_ && patterns_ == other.patterns_;
    }

private:
    enum class Kind : std::uint8_t { literal, shape, pem };

    struct Pattern {
        std::size_t length;
        Kind kind;
        std::size_t min_tail = 0; // shapes: chars of the tail's alphabet after the prefix
        bool mixed = false;       // shapes: the tail must hold a digit and a letter, or, a
                                  // parameter's, be 64 hex digits
        bool param = false;       // a signed URL's: starts at its separator, has the wide alphabet
        std::size_t shown = 0;    // bytes of the match that stay readable: `?sig=`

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

    // How far a private key without an END line goes: to the end of the text, or to the end of its
    // body, or of that no more than the ends of its lines.
    enum class Unclosed : std::uint8_t { to_the_end, by_body, by_line };
    [[nodiscard]] Found search(std::string_view text, char before, Unclosed unclosed) const;

    // A part of a text as far as a secret can reach around `at`, and what is in it.
    struct Around {
        std::size_t from; // where it starts in the text
        std::size_t to;
        Found found;
    };

    [[nodiscard]] Around around(std::string_view text, std::size_t at, Unclosed unclosed) const;
    [[nodiscard]] std::size_t
    cut_behind(std::string_view text, std::size_t at, Unclosed unclosed) const;

    std::vector<Node> nodes_;
    std::vector<Pattern> patterns_;
    // Where a pattern may start (16 § SIMD): the automaton skips straight there from its root.
    simd::MultiLiteral starts_;       // keys and PEM headers
    simd::MultiLiteral param_starts_; // signed parameters
    std::size_t longest_ = 0;
    std::size_t over_lines_ = 0; // the longest configured key that goes over several lines
};

// No key shape and no private key is taken to be longer, from its header to its END line: an RSA
// key of 16384 bits is 12.7 KB in PEM.
inline constexpr std::size_t kLongestSecret = std::size_t{16} * 1024;

// How much of a text beside a cut must be kept to see the secret the cut goes through: so much with
// what is in front of a private key's header (Span::from), or the longest configured key's length.
// `known` as for first_bytes().
[[nodiscard]] std::size_t longest_secret(const Scrubber* known);
// How far a key can go on over the lines of `text`, or from it into others. 0: nothing in it is
// a private key's header, and no configured key goes over several lines.
[[nodiscard]] std::size_t reach_over_lines(std::string_view text, const Scrubber* known);

// The first bytes of `text`, and its last ones: `max` at most, cut through no character and no
// secret. The part of a key that a cut leaves is a key to nobody any more, so a text that is
// stored, shown or sent later is cut here, or scrubbed before it is cut: never cut first and
// scrubbed then. `known`: whose keys, as they are now; null: the key shapes alone. `more` as for
// cut_before().
[[nodiscard]] std::string_view
first_bytes(std::string_view text, std::size_t max, const Scrubber* known, bool more = false);
[[nodiscard]] std::string_view
last_bytes(std::string_view text, std::size_t max, const Scrubber* known);

// The same for the first and the last lines of a text that tells how something went, where nothing
// may be lost to a guess (Scrubber::lines_before, lines_behind).
[[nodiscard]] Scrubber::Lines
first_lines(std::string_view text, std::size_t max, const Scrubber* known);
[[nodiscard]] Scrubber::Lines
last_lines(std::string_view text, std::size_t max, const Scrubber* known);

// What is handed to another model of a text, or of the part that such a cut left: without the keys
// in it (Scrubber::scrub_bodies). `known` as above.
[[nodiscard]] std::string scrubbed(std::string_view text, const Scrubber* known);
// Where that is which it takes out.
[[nodiscard]] Scrubber::Found secrets_in(std::string_view text, const Scrubber* known);
// The same for single lines (Scrubber::scrub_lines).
[[nodiscard]] std::string scrubbed_lines(std::string_view text, const Scrubber* known);
[[nodiscard]] Scrubber::Found secrets_in_lines(std::string_view text, const Scrubber* known);

// The mark of the scrubber that a text has; empty: none.
[[nodiscard]] std::string_view mark_in(std::string_view text);
// The first bytes of a text that has its marks already, `max` at most, and its last ones, `max` and
// what a mark needs at most: cut through no character and no mark.
[[nodiscard]] std::string_view first_marked(std::string_view text, std::size_t max);
[[nodiscard]] std::string_view last_marked(std::string_view text, std::size_t max);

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
    // shown may be picked. `known` as above.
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

// Whether a text has each of some keys, which come with how often there is one, as often as all of
// them together do. Two places of one key share no letters; those of different keys may, as where
// one is inside another. So nothing that the keys were is lost, wherever in the text each of them
// went. One pass over the text and the keys. At a place it looks at each key that ends there: these
// end in one another, so with n bytes of keys they are fewer than the root of 2n.
[[nodiscard]] bool holds_each(std::string_view text,
                              const std::map<std::string, std::size_t>& keys);

// How many bytes secrets_in(), secrets_in_lines(), mark_in() and holds_each() have read in this
// process, on whichever thread, each key that ends at a place as one more, and in front of the
// letters of a guess: what a test holds the cost of a page or an edit to.
[[nodiscard]] std::uint64_t bytes_searched() noexcept;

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
    char before_ = '\0'; // the last byte emitted, as find() takes it
    Mode mode_ = Mode::text;
};

} // namespace lol::config
