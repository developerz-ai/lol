#include "lol/config/scrub.hpp"

#include "lol/simd/utf8.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <deque>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <ranges>
#include <set>
#include <tuple>
#include <utility>

namespace lol::config {

char last_before(std::string_view text, char before) {
    if (text.empty()) {
        return before;
    }
    const char last = text.back();
    const char escape = text.size() > 1 ? text[text.size() - 2] : before;
    return escape == '\\' && (last == 'n' || last == 'r' || last == 't') ? '\n' : last;
}

namespace {

constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();

// A stream holds back at most this much of an unfinished key shape before it gives up waiting.
constexpr std::size_t kMaxHold = std::size_t{64} * 1024;

// A PEM header line ends within this many bytes of its BEGIN marker.
constexpr std::size_t kMaxPemHeader = 128;

// So much in front of a private key's header is read for how the string is closed that the header
// stands in: a raw one of C++ ends with its name.
constexpr std::size_t kInFront = 256;

constexpr std::string_view kPemBegin = "-----BEGIN ";
constexpr std::string_view kPemEnd = "-----END ";
constexpr std::string_view kPemDashes = "-----";

bool is_word(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

bool is_tail(char c) {
    return is_word(c) || c == '-';
}

// The value of a query parameter: base64 and percent-encoding too.
bool is_value(char c) {
    return is_tail(c) || c == '%' || c == '+' || c == '/' || c == '=' || c == '.' || c == '~';
}

// What stands before a query parameter: in a URL, in HTML, in JSON that escapes `&`.
constexpr std::array<std::string_view, 4> kSeparators{"?", "&", "&amp;", "\\u0026"};

// How a signed parameter starts, two bytes each, for a prefilter of its own: beside the keys' in
// one table they would match far more ordinary text. In rows of its 8 buckets, so that the pairs of
// a column share their first byte and no other text looks like them.
constexpr std::array<std::string_view, 14> kParamStarts{
    "?X", "&X", "?S", "&S", "?j", "&j", "&a", "\\u", "?x", "&x", "?s", "&s", "?t", "&t"};

// Every parameter, after every separator, starts with one of them.
static_assert(std::ranges::all_of(kSignedParams, [](const SignedParam& param) {
    return std::ranges::all_of(kSeparators, [&param](std::string_view separator) {
        const std::array start{separator.front(),
                               separator.size() > 1 ? separator[1] : param.text.front()};
        return std::ranges::contains(kParamStarts, std::string_view(start.data(), start.size()));
    });
}));

bool is_digit(char c) {
    return c >= '0' && c <= '9';
}

bool is_letter(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// S3's signature: a SHA-256, which may be all digits.
bool is_digest(std::string_view text) {
    constexpr std::size_t kSha256 = 64; // in hex
    return text.size() == kSha256 && std::ranges::all_of(text, [](char c) {
               return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
           });
}

// Where the line that starts at `at` ends, and where the next one starts. A text that quotes
// another writes a break as `\n`, or `\\n`.
std::pair<std::size_t, std::size_t> line_at(std::string_view text, std::size_t at) {
    for (auto end = text.find_first_of("\n\\", at); end != std::string_view::npos;
         end = text.find_first_of("\n\\", end + 1)) {
        if (text[end] == '\n') {
            return {end, end + 1};
        }
        const auto next = std::min(text.find_first_not_of('\\', end), text.size());
        if (next < text.size() && (text[next] == 'n' || text[next] == 'r')) {
            return {end, next + 1};
        }
        end = next - 1;
    }
    return {text.size(), text.size()};
}

bool is_word_letter(char c) {
    return is_digit(c) || is_letter(c);
}

bool is_base64(char c) {
    return is_digit(c) || is_letter(c) || c == '+' || c == '/' || c == '=';
}

bool is_upper(char c) {
    return c >= 'A' && c <= 'Z';
}

// The lines of a key's body are no shorter than this, but for the last one.
constexpr std::size_t kShortestLine = 16;
// From so many letters on, a name and random ones differ by more than what kinds there are.
constexpr std::size_t kLongPiece = 48;
// How far behind the last one the next piece of a key is looked for.
constexpr std::size_t kNear = 512;

// Whether letters in a row are random by their case alone, digits or not. In a long name one in six
// is a capital, in random letters one in two: of 1,523 names of real source 8 have three in ten, of
// random lines of 48 letters all but one in 200 do, and one in 5,000 of those has no digit.
bool random_case(std::string_view piece) {
    const auto capitals = static_cast<std::size_t>(std::ranges::count_if(piece, is_upper));
    const auto small = static_cast<std::size_t>(
        std::ranges::count_if(piece, [](char c) { return c >= 'a' && c <= 'z'; }));
    return piece.size() >= kLongPiece && std::min(capitals, small) * 10 >= piece.size() * 3;
}

// Whether letters and digits in a row are a piece of a key, at whatever width its lines were
// wrapped: as mixed as random ones are. `+` and `/` end a piece, as a path would be one otherwise.
bool of_key(std::string_view piece) {
    return random_case(piece) ||
           (piece.size() >= kShortestLine && std::ranges::any_of(piece, is_digit) &&
            std::ranges::any_of(piece, is_upper) &&
            std::ranges::any_of(piece, [](char c) { return is_letter(c) && !is_upper(c); }));
}

// Whether a piece with a `_` beside it is one all the same, as where the line breaks of a key were
// lost in a name. A name may be as mixed, but hardly one of this length has numbers in two places.
bool of_key_in_name(std::string_view piece) {
    std::size_t numbers = 0;
    for (std::size_t i = 0; i < piece.size(); ++i) {
        if (is_digit(piece[i]) && (i == 0 || !is_digit(piece[i - 1]))) {
            ++numbers;
        }
    }
    return random_case(piece) || (piece.size() >= kLongPiece && numbers >= 2);
}

// Whether what stands alone on a line behind a piece of a key can be more of it: a word (`PASS`) is
// not, nor a number. The first letter may be a mark: a diff's `+`.
bool goes_on(std::string_view line) {
    const auto letters = line.substr(0, line.find_last_not_of('=') + 1);
    const auto padding = line.size() - letters.size();
    if (letters.empty() || letters.contains('=') || padding > 2) {
        return false;
    }
    const auto capitals = static_cast<std::size_t>(std::ranges::count_if(letters, is_upper));
    const auto all = static_cast<std::size_t>(std::ranges::count_if(letters, is_letter));
    return padding > 0 || letters.find_first_of("+/", 1) != std::string_view::npos ||
           (all > 0 && std::ranges::any_of(letters, is_digit)) ||
           (letters.size() >= kShortestLine && capitals > 0 && capitals < all);
}

std::atomic<std::uint64_t>& searched() {
    static std::atomic<std::uint64_t> bytes{0};
    return bytes;
}

// Whether what stands in front of a key's letters has this on each line: a number and blanks may
// differ, as in `web-1 | MIIE`.
bool is_same_in_front(char c) {
    return !is_digit(c) && c != ' ' && c != '\t';
}

// The base64 that ends a line of a key, and what the line has in front of it. What a source puts
// behind it (a quote, a comma, a `+` that joins two strings) is left out.
struct LineEnd {
    std::string_view front;
    std::string_view letters; // without the `=` at its end
};

LineEnd line_end(std::string_view line) {
    line = line.substr(0, line.find_last_not_of(" \t\r") + 1);
    if (const auto before = line.find_last_not_of("+ \t");
        line.ends_with('+') && before != std::string_view::npos &&
        std::string_view("\"'`").contains(line[before])) {
        line = line.substr(0, before);
    }
    while (!line.empty() && !is_base64(line.back())) {
        line.remove_suffix(1);
    }
    line = line.substr(0, line.find_last_not_of('=') + 1);
    auto from = line.size();
    while (from > 0 && is_base64(line[from - 1]) && line[from - 1] != '=') {
        --from;
    }
    return {.front = line.substr(0, from), .letters = line.substr(from)};
}

// Where the base64 of a line that has nothing else ends, when it is random by its case: with its
// `+` and `/`, which would be a path's on any other line. Quotes, a number and a prefix are nothing
// else: `web-1 | `, `k.pem:7:`, and `k.pem-8-`, but not the `en-` of a URL. 0: it is not such a
// line.
std::size_t bare_line_end(std::string_view line) {
    const auto letters = line_end(line).letters;
    const auto at = static_cast<std::size_t>(letters.data() - line.data());
    const auto front = line.substr(0, line.substr(0, at).find_last_not_of(" \t") + 1);
    const bool numbered =
        front.ends_with('-') && front.size() > 1 && is_digit(front[front.size() - 2]);
    const bool alone = std::ranges::none_of(front, is_letter) || front.ends_with(':') ||
                       front.ends_with('|') || numbered;
    const auto end = at + letters.size();
    return alone && random_case(letters) && !line.substr(end).starts_with('(') ? end : 0;
}

// The body of a private key that has no END line, from behind its header at `at`: where the last
// piece of it ends, `at` when what follows is no body. It goes on for as long as the next piece of
// a key is near, whatever stands between: a break, a line number, a file's name, a quote, the lines
// that say how the key is encrypted; but not past the header of another one.
std::size_t pieces_end(std::string_view text, std::size_t at) {
    text = text.substr(0, text.find(kPemBegin, at));
    auto end = at;
    auto i = at;
    auto line_stop = i; // where this one ends, and where the next one starts
    auto next_line = i;
    while (i < text.size() && i - end <= kNear) {
        // At the break, as the `n` of an escaped one is a letter to the next piece.
        if (i >= line_stop) {
            const auto line = next_line;
            std::tie(line_stop, next_line) = line_at(text, line);
            // What ends a longer line is not near: the hash at the end of a minified file.
            const auto size =
                line_stop - line <= kNear ? bare_line_end(text.substr(line, line_stop - line)) : 0;
            if (size > 0) {
                end = line + size;
                i = end;
                continue;
            }
        }
        const auto from = i;
        while (i < text.size() && (is_digit(text[i]) || is_letter(text[i]))) {
            ++i;
        }
        const auto piece = text.substr(from, i - from);
        // What is called is a name, however long and mixed it is.
        const bool called = i < text.size() && text[i] == '(';
        const bool in_name =
            (from > at && text[from - 1] == '_') || (i < text.size() && text[i] == '_');
        if (!called && of_key(piece) && (!in_name || of_key_in_name(piece))) {
            end = i;
        }
        i += i == from ? 1 : 0;
    }
    // The rest of that line, then the lines that are nothing but base64 behind a number or a name:
    // full ones that are less mixed, and the last one, which is shorter.
    while (end > at) {
        while (end < text.size() && (is_base64(text[end]) ||
                                     text.substr(end).starts_with("\\/"))) { // as JSON may have it
            ++end;
        }
        // No line of a key is longer: one that is may hold the next key, and is not read for each.
        const auto near = text.substr(0, end + kNear);
        const auto [stop, next] = line_at(near, end);
        const auto last = line_at(near, next).first;
        const auto line = near.substr(next, last - next);
        auto size = line.size();
        while (size > 0 && !is_base64(line[size - 1])) { // a quote, a comma
            --size;
        }
        auto from = size;
        while (from > 0 && (is_base64(line[from - 1]) || line[from - 1] == '\\')) {
            --from;
        }
        const auto before = line.substr(0, from);
        if ((last == near.size() && near.size() < text.size()) ||
            !goes_on(line.substr(from, size - from)) ||
            std::ranges::any_of(near.substr(end, stop - end), is_letter) ||
            (std::ranges::any_of(before, is_letter) &&
             !std::string_view(":-|").contains(before.back()))) {
            break;
        }
        end = next + size;
        if (size - from < kShortestLine) {
            break;
        }
    }
    return end;
}

// Whether a text is nothing but lines of base64, as the body of a key is and what tells of a
// failure is not: a word that stands alone (`FAIL`) may be a key's last line, but not all of it.
bool only_base64(std::string_view text) {
    bool body = false;
    for (std::size_t at = 0; at < text.size();) {
        const auto [stop, next] = line_at(text, at);
        const auto line = text.substr(at, stop - at);
        at = next;
        const auto [front, letters] = line_end(line);
        const bool blank = line.find_first_not_of(" \t\r") == std::string_view::npos;
        const bool last = next >= text.size();
        if (!blank &&
            (std::ranges::any_of(front, is_letter) || (letters.size() < kShortestLine && !last))) {
            return false;
        }
        body = body || letters.size() >= kShortestLine;
    }
    return body;
}

// Whether letters are random, and as many as the smallest key has: words, even many of them, lack a
// digit or a capital.
bool random_letters(std::string_view letters) {
    constexpr std::size_t kLeast = 40;
    return letters.size() >= kLeast && std::ranges::any_of(letters, is_upper) &&
           std::ranges::any_of(letters, [](char c) { return c >= 'a' && c <= 'z'; }) &&
           std::ranges::any_of(letters, [](char c) { return is_digit(c) || c == '+' || c == '/'; });
}

// Letters of base64, in the pieces that a text has them in.
using Pieces = std::vector<std::string_view>;

// Without the `+` of a diff or the `//` of a comment on each of them, which are base64, too.
Pieces without_sign(Pieces pieces) {
    while (!pieces.empty() && std::ranges::all_of(pieces, [&pieces](std::string_view piece) {
        return !piece.empty() && piece.front() == pieces.front().front() &&
               !is_word_letter(piece.front());
    })) {
        std::ranges::for_each(pieces, [](std::string_view& piece) { piece.remove_prefix(1); });
    }
    return pieces;
}

std::size_t letters_in(const Pieces& pieces) {
    return std::accumulate(pieces.begin(), pieces.end(), std::size_t{0}, [](auto sum, auto piece) {
        return sum + piece.size();
    });
}

// How many letters a private key has that starts with these, by what they say themselves, whatever
// its seed is and however its lines were cut: they start with the name of OpenSSH's format, which
// does not say it, so all there are; or with a DER SEQUENCE that has a number (PKCS#8, PKCS#1,
// SEC1) or a SEQUENCE (an encrypted PKCS#8) first. 0: they start no key.
std::size_t letters_of_key(const Pieces& pieces) {
    // `openssh-key-v1`, a zero, and the first three bytes of how long the cipher's name is.
    constexpr std::string_view kOpenssh = "b3BlbnNzaC1rZXktdjEAAAAA";
    constexpr std::string_view kLetters =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string start;
    for (const auto piece : pieces) {
        start += piece.substr(0, kOpenssh.size() - start.size());
    }
    if (start == kOpenssh) {
        const auto size = letters_in(pieces);
        return size > start.size() && size % 4 != 1 ? size : 0;
    }
    if (start.size() < kOpenssh.size()) {
        return 0;
    }
    std::uint64_t bits = 0; // of the first six bytes
    for (const char letter : std::string_view(start).substr(0, 8)) {
        bits = bits << 6U | kLetters.find(letter);
    }
    const auto byte = [bits](std::size_t at) -> std::size_t {
        return bits >> (40 - 8 * at) & 0xFFU;
    };
    // The length, or how many bytes that has: one of three is of more than a key may have.
    auto length = byte(1);
    std::size_t at = 2;
    if (length == 0x81) {
        length = byte(2);
        at = 3;
    } else if (length == 0x82) {
        length = byte(2) << 8U | byte(3);
        at = 4;
    }
    const bool starts = byte(0) == 0x30 && (byte(at) == 0x02 || byte(at) == 0x30);
    return starts ? ((at + length) * 4 + 2) / 3 : 0;
}

bool is_whole_key(const Pieces& pieces) {
    const auto letters = letters_of_key(pieces);
    return letters > 0 && letters == letters_in(pieces);
}

// The same where lines of something else stand between a key's: its own are those of the width that
// most have. Its last one, which is shorter, is not among them, so less than a line is missing.
bool has_whole_key(Pieces pieces) {
    std::map<std::size_t, std::size_t> widths;
    for (const auto piece : pieces) {
        ++widths[piece.size()];
    }
    if (widths.empty()) {
        return false;
    }
    const auto width =
        std::ranges::max_element(widths, {}, &std::pair<const std::size_t, std::size_t>::second)
            ->first;
    std::erase_if(pieces, [width](std::string_view piece) { return piece.size() != width; });
    const auto letters = letters_of_key(pieces);
    const auto there = letters_in(pieces);
    return letters >= there && letters - there < width;
}

// Whether letters that stand in lines one below the other are those of a key: random ones, in one
// width on half of the lines at least, or uneven but random by their case alone. Names of one width
// may be as mixed, but they are alike: in half of 698 lists of real source more than one letter in
// two was the one above it. In a key it is one in 64, and was 13 % at most in those tried.
bool wrapped_lines(const Pieces& lines) {
    if (lines.size() < 2) {
        return false;
    }
    std::vector<std::size_t> widths;
    std::ranges::transform(lines, std::back_inserter(widths), &std::string_view::size);
    std::ranges::sort(widths);
    const auto width = widths.at(widths.size() / 2);
    std::string letters;
    std::string of_width;
    std::size_t places = 0;
    std::size_t same = 0;
    std::string_view above;
    for (const auto line : lines) {
        letters += line;
        of_width += line.size() == width ? line : std::string_view();
        for (std::size_t i = 0; i < std::min(line.size(), above.size()); ++i) {
            ++places;
            same += line[i] == above[i] ? 1U : 0U;
        }
        above = line;
    }
    // Four letters or fewer may be the same by chance: a short key's last line has no more.
    const bool alike = same >= 5 && same * 5 >= places;
    const bool one_width = of_width.size() * 2 >= width * lines.size();
    return !alike && ((one_width && random_letters(of_width)) || random_case(letters));
}

// The next letters of a text from `at` on; empty: there are no more.
std::string_view next_run(std::string_view text, std::size_t at) {
    const auto in_run = [&](std::size_t i) { return is_base64(text[i]) && text[i] != '='; };
    while (at < text.size() && !in_run(at)) {
        ++at;
    }
    const auto from = at;
    while (at < text.size() && in_run(at)) {
        ++at;
    }
    return text.substr(from, at - from);
}

// All the letters of a text, as where a key was folded into a line, or into groups. `padding`: an
// empty piece where a `=` has none in front of it, as on a last line that has no more.
Pieces runs_of(std::string_view text, bool padding = false) {
    Pieces runs;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto from = i;
        while (i < text.size() && is_base64(text[i]) && text[i] != '=') {
            ++i;
        }
        if (i > from || (padding && text[i] == '=' && (i == 0 || !is_base64(text[i - 1])))) {
            runs.push_back(text.substr(from, i - from));
        }
    }
    return runs;
}

// Whether a line starts a private key, by its format.
bool starts_key(std::string_view line) {
    return line.size() >= kLongPiece && letters_of_key({line}) > 0;
}

// How many letters the last line of a key has that starts with this one, by the length it says. 0:
// there is no other, or fewer than 16, which a word has, too (`error: step failed`).
std::size_t last_letters(std::string_view first) {
    const auto all = letters_of_key({first});
    const auto rest = all > first.size() ? all % first.size() : 0;
    return rest < kShortestLine ? 0 : rest;
}

// Where the body ends, `at` when there is none. By its pieces, and by what its first line says:
// that may lack a digit, and a `+` or `/` may part the last line into pieces that are none by
// themselves.
std::size_t body_end(std::string_view text, std::size_t at) {
    text = text.substr(0, text.find(kPemBegin, at));
    auto end = pieces_end(text, at);
    text = text.substr(0, end + std::min(kNear, text.size() - end));
    std::size_t rest = 0;
    while (at < text.size()) {
        const auto [stop, next] = line_at(text, at);
        const auto to_stop = text.substr(0, stop);
        for (auto run = next_run(to_stop, at); !run.empty();) {
            const auto run_end = static_cast<std::size_t>(run.data() - text.data()) + run.size();
            if (rest > 0 && run.size() == rest) {
                return std::max(end, run_end);
            }
            if (rest == 0 && starts_key(run)) {
                rest = last_letters(run);
                end = std::max(end, run_end);
            }
            run = next_run(to_stop, run_end);
        }
        at = next;
    }
    return end;
}

// Whether letters behind `front` are the name of what belongs to something: `pem::ParsesPKCS8Keys`,
// `Pem.ParsesPKCS8Keys`, `App\Tests\ParsesPKCS8Keys`; not `\tMIIE`, as JSON has a tab.
bool is_member(std::string_view front, char first) {
    const auto word = front.substr(0, front.find_last_not_of('\\') + 1);
    return front.ends_with("::") ||
           (front.ends_with('.') && front.size() > 1 && is_letter(front[front.size() - 2])) ||
           (word.size() < front.size() && !word.empty() && is_letter(word.back()) &&
            is_upper(first));
}

// What stands in front of letters on their line, as a number that others with the same in front of
// them have, too. It is read once for all the letters of a line: one may have megabytes of them.
class Front {
public:
    // To the next letters of the line, which start at `to`.
    void read(std::string_view line, std::size_t to) {
        searched().fetch_add(to - std::min(at_, to), std::memory_order_relaxed);
        for (; at_ < to; ++at_) {
            hash_ = is_same_in_front(line[at_])
                        ? (hash_ ^ static_cast<unsigned char>(line[at_])) * kPrime
                        : hash_;
            letter_ = letter_ || is_letter(line[at_]);
        }
    }

    [[nodiscard]] std::uint64_t hash() const { return hash_; }

    [[nodiscard]] bool has_letter() const { return letter_; }

private:
    static constexpr std::uint64_t kPrime = 0x100000001B3; // FNV-1a's
    std::uint64_t hash_ = 0xCBF29CE484222325;
    std::size_t at_ = 0;
    bool letter_ = false;
};

// What goes of the lines that start in text[from, to), which may be the body of a private key: the
// base64 at a line's end that is as mixed as a key, or stands alone, or is the last there is of it,
// at `last`; and a long run that is random, wherever it stands. And any that is as long as one of
// these and has the same in front of it: one line of a key in some has no digit. The last line of a
// key has as many as its first one says. Not a name with more behind it, as in
// `--- FAIL: TestParsePKCS8PrivateKey (0.00s)`. Nor what is further on its line than a key is long.
std::vector<std::pair<std::size_t, std::size_t>>
guessed(std::string_view text, std::size_t from, std::size_t to, std::size_t last) {
    std::vector<std::tuple<std::uint64_t, std::size_t, std::size_t>> runs; // front, begin, end
    std::set<std::pair<std::uint64_t, std::size_t>> known;                 // front, letters
    std::size_t rest = 0; // the letters of a key's last line
    const auto far = from + kLongestSecret;
    const auto look = [&](Front& front, std::string_view letters, bool whole) {
        const auto begin = static_cast<std::size_t>(letters.data() - text.data());
        if (letters.empty() || begin >= far) {
            return;
        }
        const auto end = std::min(text.find_first_not_of('=', begin + letters.size()), text.size());
        const auto before = text.substr(from, begin - from);
        // The first line of a key is mostly what its format says, so it is not as mixed.
        const bool first = starts_key(letters);
        const bool random = random_case(letters) || first;
        if (text.substr(end).starts_with('(') || (!random && is_member(before, letters.front()))) {
            return;
        }
        front.read(text.substr(from), begin - from);
        const bool alone = letters.size() >= kShortestLine && !front.has_letter();
        const bool mixed = before.ends_with('_') ? of_key_in_name(letters) : of_key(letters);
        if (random || (whole && (alone || mixed || end == last))) {
            known.emplace(front.hash(), letters.size());
        }
        if (first && rest == 0) {
            rest = last_letters(letters);
            known.emplace(front.hash(), rest);
        }
        if (runs.empty() || std::get<1>(runs.back()) != begin) { // seen: a long one, at the end
            runs.emplace_back(front.hash(), begin, end);
        }
    };
    while (from < to) {
        const auto [stop, next] = line_at(text, from);
        const auto to_stop = text.substr(0, stop);
        Front front;
        for (auto at = from; at < std::min(stop, far);) {
            const auto run = next_run(to_stop, at);
            if (run.size() >= kLongPiece || run.size() == rest) {
                look(front, run, false);
            }
            at = static_cast<std::size_t>(run.data() - text.data()) + run.size();
        }
        look(front, line_end(to_stop.substr(from)).letters, true);
        from = next;
    }
    std::vector<std::pair<std::size_t, std::size_t>> gone;
    for (const auto& [front, begin, end] : runs) {
        const auto letters = text.substr(begin, end - begin);
        if (known.contains({front, letters.find_last_not_of('=') + 1})) {
            gone.emplace_back(begin, end);
        }
    }
    return gone;
}

// Where the letters end that stand right behind the header at `body` on its line, as where a shell
// lost the breaks of a key; `body`: there are none, and the header may only be named.
std::size_t header_line_end(std::string_view text, std::size_t body) {
    text = text.substr(0, line_at(text, body).first);
    const auto first = std::min(text.find_first_not_of(" \t", body), text.size());
    if (const auto run = next_run(text, first); run.data() != text.data() + first || !of_key(run)) {
        return body;
    }
    const auto end = body_end(text, body);
    const auto rest = std::min(text.find_first_not_of(" \t", end), text.size());
    return goes_on(text.substr(rest)) ? text.size() : end; // the last ones, if they are few
}

// Whether they are of one length, the last one shorter or not.
bool one_width(const Pieces& runs) {
    return !runs.empty() && std::ranges::all_of(runs, [&runs](const std::string_view& run) {
        return run.size() == runs.front().size() ||
               (&run == &runs.back() && run.size() < runs.front().size());
    });
}

// What the backslash at `at` and what is behind it stand for, and where that ends.
std::pair<char, std::size_t> escape_at(std::string_view text, std::size_t at) {
    const char kind = at + 1 < text.size() ? text[at + 1] : '\n';
    if (kind == 'n' || kind == 'r') {
        return {'\n', at + 2};
    }
    if (kind == 't') {
        return {'\t', at + 2};
    }
    if (kind == 'u' || kind == 'x') { // `\u002B` is how some write a `+` in JSON
        const auto number = text.substr(at + 2, kind == 'u' ? 4 : 2);
        unsigned code = 0;
        const auto [end, ec] =
            std::from_chars(number.data(), number.data() + number.size(), code, 16);
        if (ec == std::errc() && end == number.data() + number.size() && code < 0x80) {
            return {static_cast<char>(code), at + 2 + number.size()};
        }
    }
    return {kind, at + 2};
}

std::string unescaped(std::string_view text) {
    std::string out;
    for (std::size_t i = 0; i < text.size();) {
        const auto [sign, next] = text[i] == '\\' ? escape_at(text, i) : std::pair(text[i], i + 1);
        out += sign;
        i = next;
    }
    return out;
}

// What starts a comment in the languages that look the same here. One that `/*` starts ends at a
// `*/`, any other with its line.
using Comments = std::array<std::string_view, 3>;
constexpr std::array<Comments, 6> kComments{{
    {},           // also where all of the source is one
    {"//", "/*"}, // in Rust and Swift a `#` belongs to a string: r#"…"#
    {"//", "/*", "#"},
    {"--", "/*"},
    {";"},
    {"'"},
}};

// Where the comment that starts at `at` ends; `at`: none does.
std::size_t comment_end(std::string_view text, std::size_t at, const Comments& comments) {
    const auto start = std::ranges::find_if(comments, [&](std::string_view sign) {
        return !sign.empty() && text.substr(at).starts_with(sign);
    });
    if (start == comments.end()) {
        return at;
    }
    const std::string_view end = *start == "/*" ? "*/" : "\n";
    const auto found = text.find(end, at + start->size());
    return found == std::string_view::npos ? text.size() : found + end.size();
}

constexpr std::string_view kQuotes = "\"'`"; // each opens a string and closes that one

// What closes the raw string of C++ that starts at `at`, R"name(…)name": all of `)name"`, which is
// one letter shorter than what opens it. Empty: none starts there.
std::string raw_closer(std::string_view text, std::size_t at) {
    constexpr std::size_t kLongestName = 16;
    constexpr std::string_view kOpener = "R\"";
    if (!text.substr(at).starts_with(kOpener)) {
        return {};
    }
    const auto name = text.substr(at + kOpener.size(), kLongestName + 1);
    const auto end = name.find_first_of(" \t\r\n()\\");
    const bool opens = end != std::string_view::npos && name[end] == '(';
    return opens ? ")" + std::string(name.substr(0, end)) + '"' : std::string();
}

// What may close the raw string that a private key's header stands in: `front` ends with that, and
// may name others, in a comment or inside of the right one. No order tells which it is.
std::set<std::string> open_raw(std::string_view front) {
    std::set<std::string> closers;
    for (auto at = front.find("R\""); at != std::string_view::npos;
         at = front.find("R\"", at + 1)) {
        closers.insert(raw_closer(front, at));
    }
    closers.erase("");
    return closers;
}

// Where the last raw string starts that `closer` ends, in a text that shows it only once it is
// unescaped `levels` times.
std::size_t raw_start(std::string_view text, std::string_view closer, int levels) {
    auto at = text.size();
    for (bool here = false; !here && at > 0;) {
        std::string rest(text.substr(--at));
        for (int level = 0; level < levels; ++level) {
            rest = unescaped(rest);
        }
        here = raw_closer(rest, 0) == closer;
    }
    return at;
}

// One way to read a text as the source of a program: what opens a string, and what a comment.
struct Way {
    std::string_view quotes;
    Comments comments;
    bool raw = false; // whether R"name( opens a string, too
};

// The letters of a key that stand in the strings of a source. What joins those is outside of them:
// a `+`, a comma, a call, blanks, a comment.
class Strings {
public:
    Strings(std::string_view text, Way way) : text_(text), way_(way), rest_(text.size() + 1) {}

    // `closer`: of the string that the text starts in; empty: it starts in none. Empty when there
    // is no key.
    std::string_view letters(std::string closer) {
        std::string out;
        std::vector<std::pair<std::size_t, std::size_t>> closed; // where, and the letters by then
        for (std::size_t i = 0; i < text_.size();) {
            if (closer.empty()) {
                i = open(i, closer);
            } else if (text_[i] == closer.front() && text_.substr(i).starts_with(closer)) {
                i += closer.size();
                closer.clear();
                if (const auto& rest = rest_[i]) { // from here on it is as it was the last time
                    out += *rest;
                    break;
                }
                closed.emplace_back(i, out.size());
            } else {
                const auto [sign, next] =
                    text_[i] == '\\' ? escape_at(text_, i) : std::pair(text_[i], i + 1);
                i = next;
                if (is_base64(sign) && sign != '=') {
                    if (out.empty() && sign != 'M' && sign != 'b') {
                        return {}; // neither a SEQUENCE nor OpenSSH's name starts so
                    }
                    out += sign;
                }
            }
        }
        const std::string_view all = walked_.emplace_back(std::move(out));
        for (const auto& [at, letters] : closed) {
            rest_[at] = all.substr(letters);
        }
        return all;
    }

private:
    // Outside of a string: past a comment, what opens a string, or one letter.
    std::size_t open(std::size_t at, std::string& closer) const {
        if (const auto end = comment_end(text_, at, way_.comments); end > at) {
            return end;
        }
        closer = way_.raw ? raw_closer(text_, at) : std::string();
        if (!closer.empty()) {
            return at + closer.size() + 1;
        }
        // Where a `'` opens no string, it may stand around a letter that is a quote.
        if (!way_.quotes.contains('\'') && text_.substr(at).starts_with("'\"'")) {
            return at + 3;
        }
        if (way_.quotes.contains(text_[at])) {
            closer = text_[at];
        }
        return at + 1;
    }

    std::string_view text_;
    Way way_;
    std::deque<std::string> walked_; // the letters of each walk
    // Those behind each place where one went out of a string: whoever goes out there has the same.
    std::vector<std::optional<std::string_view>> rest_;
};

// Whether a text is the source of a program with all of a key in its strings, and what closes the
// one that the header stands in where only `front` tells: what stands before the header, with the
// name of a raw string. Empty: the text alone tells that it is a key.
// Which language it is in is not known, so each way is tried: with which comments; whether a `'`
// opens a string or stands in a number (1'000), a name (x') or a lifetime ('a); whether R"x"+f(…)
// is a raw string of C++ or Python's R"x"; whether the header stands in a string. No other than the
// right one gives a key.
std::optional<std::string> key_in_strings(std::string_view front, std::string_view text) {
    if (text.find_first_of(kQuotes) == std::string_view::npos) {
        return std::nullopt; // most texts, at a tenth of the time
    }
    // What is not in the text makes no difference.
    const auto absent = [text](std::string_view sign) { return !text.contains(sign); };
    std::vector<std::string> closers{"", "\"", "'", "`"};
    std::erase_if(closers, absent);
    auto raw = open_raw(front);
    std::erase_if(raw, absent);
    std::vector<Comments> all_comments;
    for (auto comments : kComments) {
        std::ranges::replace_if(comments, absent, "");
        if (!std::ranges::contains(all_comments, comments)) {
            all_comments.push_back(comments);
        }
    }
    const bool one_quote = absent("'") && absent("`");
    for (const auto quotes : {kQuotes, kQuotes.substr(0, 1)}) {
        for (const auto& comments : all_comments) {
            for (const bool has_raw : {false, true}) {
                Strings strings(text, {.quotes = quotes, .comments = comments, .raw = has_raw});
                const auto is_key = [&strings](const std::string& closer) {
                    return is_whole_key({strings.letters(closer)});
                };
                if ((!has_raw || !absent("R\"")) && std::ranges::any_of(closers, is_key)) {
                    return "";
                }
                if (has_raw) {
                    if (const auto it = std::ranges::find_if(raw, is_key); it != raw.end()) {
                        return *it;
                    }
                }
            }
        }
        if (one_quote) {
            break;
        }
    }
    return std::nullopt;
}

// Whether the lines of a text have all of a key with something else in front of the letters or
// behind them: `{"msg":"MIIE…","ts":17}`, `MIIE…<br>`, `MIIE… # web`. Its letters are then the
// first base64 of each line, or the second and so on, counted from the line's start or from its
// end, or the longest. Or they are every second run of all, third or fourth, where something else
// stands for a break (`&#10;`). Lines of something else may stand between them. One that is
// encrypted has no structure, but lines that are too long and too mixed for names or hashes.
// `text`: from behind the header to the END line, so it starts and ends within a line.
bool in_columns(std::string_view text) {
    const auto is_key = [](Pieces letters) {
        letters = without_sign(std::move(letters));
        if (is_whole_key(letters) || has_whole_key(letters)) {
            return true;
        }
        std::erase_if(letters, [](std::string_view run) { return run.size() < kLongPiece; });
        std::string all;
        std::ranges::for_each(letters, [&all](std::string_view run) { all += run; });
        return one_width(letters) && wrapped_lines(letters) && random_case(all);
    };
    std::vector<Pieces> from_start;
    std::vector<Pieces> from_end;
    Pieces longest;
    const auto last = text.rfind('\n') + 1; // npos + 1: there is one line
    for (auto at = std::min(line_at(text, 0).second, text.size()); at < last;) {
        const auto [stop, next] = line_at(text, at);
        const auto runs = runs_of(text.substr(at, stop - at), true);
        at = next;
        from_start.resize(std::max(from_start.size(), runs.size()));
        from_end.resize(from_start.size());
        for (std::size_t i = 0; i < runs.size(); ++i) {
            from_start[i].push_back(runs[i]);
            from_end[i].push_back(runs[runs.size() - 1 - i]);
        }
        if (!runs.empty()) {
            longest.push_back(*std::ranges::max_element(runs, {}, &std::string_view::size));
        }
    }
    if (is_key(longest) || std::ranges::any_of(from_start, is_key) ||
        std::ranges::any_of(from_end, is_key)) {
        return true;
    }
    const auto runs = runs_of(text, true);
    for (std::size_t step = 2; step <= 4; ++step) {
        for (std::size_t first = 0; first < std::min(step, runs.size()); ++first) {
            Pieces letters;
            for (auto i = first; i < runs.size(); i += step) {
                letters.push_back(runs[i]);
            }
            if (is_key(std::move(letters))) {
                return true;
            }
        }
    }
    return false;
}

// Whether what stands between the header of a private key and its END line is its body, at whatever
// width that was wrapped: by its structure, or by its letters where it has none, as a key that is
// encrypted under its `DEK-Info:`, or not all of it is there, or something else is between.
// `before`: the end of what stands in front of the header. The key starts in there where a raw
// string does whose name it is known by, else at its end; none: it is no key.
std::optional<std::size_t> wrapped_key(std::string_view before, std::string_view between) {
    if (between.contains(kPemBegin)) {
        return std::nullopt; // which is looked at by itself
    }
    // JSON may have a source in it, and other JSON that one, but hardly any deeper.
    std::string ahead(before);
    std::string text(between);
    for (int level = 0; level < 6; ++level) {
        if (is_whole_key(runs_of(text)) || in_columns(text)) {
            return before.size();
        }
        if (const auto closer = key_in_strings(ahead, text)) {
            return closer->empty() ? before.size() : raw_start(before, *closer, level);
        }
        if (!text.contains('\\')) {
            break;
        }
        ahead = unescaped(ahead);
        text = unescaped(text);
    }
    // The ends of the lines above the END line, and of all by what the lines have in front of them:
    // a comment has something else there than a key's line, and so may each line of a log.
    Pieces above;
    std::map<std::string, Pieces> groups;
    for (std::size_t at = 0; at < text.size();) {
        const auto [stop, next] = line_at(text, at);
        const auto line = std::string_view(text).substr(at, stop - at);
        at = stop == text.size() ? stop : next;
        // Behind its letters a line of a key has nothing but what a source needs there. Any other
        // sign ends what stands in front of them: of the END line's, or of none on a blank line.
        const auto end = line.find_last_not_of(" \t\r");
        if (end == std::string_view::npos ||
            (!is_base64(line[end]) && !std::string_view("\"'`,;\\").contains(line[end]))) {
            continue;
        }
        if (const auto [front, letters] = line_end(line); !letters.empty()) {
            std::string same;
            std::ranges::copy_if(front, std::back_inserter(same), is_same_in_front);
            groups[std::move(same)].push_back(letters);
            if (stop < text.size()) {
                above.push_back(letters);
            }
        }
    }
    for (auto& lines : groups | std::views::values) {
        lines = without_sign(std::move(lines));
    }
    auto runs = runs_of(text);
    std::erase(runs, "+"); // which joins two strings of a source
    const bool is_key =
        is_whole_key(without_sign(std::move(above))) ||
        std::ranges::any_of(groups | std::views::values, is_whole_key) ||
        std::ranges::any_of(groups | std::views::values, wrapped_lines) ||
        (runs.size() == 1 ? random_letters(runs.front()) : one_width(runs) && wrapped_lines(runs));
    return is_key ? std::optional(before.size()) : std::nullopt;
}

// The return of a line end of two bytes, also where the text ends between them. A configured key is
// looked for without it, so it is the same one with Unix and with Windows line ends.
bool is_return(std::string_view text, std::size_t at) {
    return text[at] == '\r' && (at + 1 == text.size() || text[at + 1] == '\n');
}

// The returns that a search has passed over, but for those that are too far back to be in a match
// that is still open.
void pass_return(std::deque<std::size_t>& returns, std::size_t at, std::size_t longest) {
    returns.push_back(at);
    while (returns.front() + longest < at) {
        returns.pop_front();
    }
}

// Where a match of `length` bytes starts that ends behind `last`: further back by the `returns`
// that were passed in it.
std::size_t start_of(std::size_t last, std::size_t length, const std::deque<std::size_t>& returns) {
    auto begin = last + 1 - length;
    for (const auto at : std::views::reverse(returns)) {
        if (at < begin) {
            break;
        }
        --begin;
    }
    return begin;
}

using Edge = std::pair<unsigned char, std::uint32_t>;

// The run of tail characters a prefix stands in front of, scanned once however many prefixes fall
// inside it.
class TailRun {
public:
    TailRun(std::string_view text, bool (*in_tail)(char)) : text_(text), in_tail_(in_tail) {}

    // The end of the run that holds `from`.
    std::size_t end_after(std::size_t from) {
        if (begin_ == std::string_view::npos || from < begin_ || from > end_) {
            begin_ = from;
            digit_end_ = 0;
            letter_end_ = 0;
            for (end_ = from; end_ < text_.size() && (in_tail_(text_[end_]) || escaped_slash(end_));
                 ++end_) {
                if (is_digit(text_[end_])) {
                    digit_end_ = end_ + 1;
                } else if (is_letter(text_[end_])) {
                    letter_end_ = end_ + 1;
                }
            }
        }
        return end_;
    }

    // Whether the run holds a digit and a letter at `from` or later.
    [[nodiscard]] bool mixed_after(std::size_t from) const {
        return digit_end_ > from && letter_end_ > from;
    }

private:
    // JSON may write a value's `/` as `\/`, and JSON in JSON as `\\/`; a chunk may end in between.
    [[nodiscard]] bool escaped_slash(std::size_t at) const {
        constexpr std::size_t kDeepest = 4; // backslashes: JSON in JSON in JSON
        if (text_[at] != '\\' || !in_tail_('/')) {
            return false;
        }
        const auto slash = text_.substr(at, kDeepest + 1).find_first_not_of('\\');
        return slash == std::string_view::npos ? text_.size() - at <= kDeepest
                                               : text_[at + slash] == '/';
    }

    std::string_view text_;
    bool (*in_tail_)(char);
    std::size_t begin_ = std::string_view::npos;
    std::size_t end_ = 0;
    std::size_t digit_end_ = 0; // one past the last digit
    std::size_t letter_end_ = 0;
};

// Finds where the END line of a private key ends whose body starts at `body`, each time further on;
// npos: there is none.
class Footers {
public:
    explicit Footers(std::string_view text) : text_(text) {}

    // Whatever its label is, however far on.
    std::size_t any(std::size_t body) {
        if (at_ != std::string_view::npos && at_ < body) {
            at_ = text_.find(kPemEnd, body);
        }
        const auto close = at_ == std::string_view::npos
                               ? std::string_view::npos
                               : text_.find(kPemDashes, at_ + kPemEnd.size());
        return close == std::string_view::npos ? close : close + kPemDashes.size();
    }

    // That of a key with this label whose header starts at `begin`, all of it no longer than a key
    // is: one further on, of anything else, or behind the next header with the label, is no END of
    // it.
    std::size_t of(std::string_view label, std::size_t begin, std::size_t body) {
        if (!read_) { // all of them at once: each header may have another label
            read_ = true;
            read(kPemBegin, body, &Lines::begins);
            read(kPemEnd, body, &Lines::ends);
        }
        const auto known = by_label_.find(label);
        if (known == by_label_.end()) {
            return std::string_view::npos;
        }
        const auto next = [body](const std::vector<std::size_t>& lines) {
            const auto at = std::ranges::lower_bound(lines, body);
            return at == lines.end() ? std::string_view::npos : *at;
        };
        const auto at = next(known->second.ends);
        const auto line = kPemEnd.size() + label.size() + kPemDashes.size();
        return at < next(known->second.begins) && at + line - begin <= kLongestSecret
                   ? at + line
                   : std::string_view::npos;
    }

private:
    struct Lines { // where each starts
        std::vector<std::size_t> begins;
        std::vector<std::size_t> ends;
    };

    void read(std::string_view mark, std::size_t at, std::vector<std::size_t> Lines::* lines) {
        for (at = text_.find(mark, at); at != std::string_view::npos;
             at = text_.find(mark, at + mark.size())) {
            const auto line = text_.substr(at + mark.size(), kMaxPemHeader);
            if (const auto end = line.find(kPemDashes); end != std::string_view::npos) {
                (by_label_[line.substr(0, end)].*lines).push_back(at);
            }
        }
    }

    std::string_view text_;
    std::size_t at_ = 0; // of any(): the next one
    bool read_ = false;
    std::map<std::string_view, Lines> by_label_;
};

using Span = Scrubber::Span;

// Of sorted ones, those that share letters or touch as one. In place: a text may have millions.
void join(std::vector<Span>& spans) {
    auto last = spans.begin();
    for (auto it = spans.begin(); it != spans.end(); ++it) {
        if (it->begin <= last->end) {
            last->end = std::max(last->end, it->end);
            last->from = std::min(last->from, it->from);
        } else {
            *++last = *it;
        }
    }
    spans.erase(spans.empty() ? last : last + 1, spans.end());
}

// Sorted and joined, the guesses by themselves. A guess goes as far as each key that shares letters
// with it: what it would leave of that is a key to nobody.
std::vector<Span> merged(std::vector<Span> keys) {
    std::ranges::sort(keys, {}, [](const Span& span) { return std::pair(span.guess, span.begin); });
    const auto first = std::ranges::find(keys, true, &Span::guess);
    std::vector<Span> guesses(first, keys.end());
    keys.erase(first, keys.end());
    join(keys);
    join(guesses);
    auto key = keys.begin();
    for (auto& guess : guesses) {
        key = std::find_if(key, keys.end(), [&](const Span& k) { return k.end > guess.begin; });
        for (auto it = key; it != keys.end() && it->begin < guess.end; ++it) {
            guess.begin = std::min(guess.begin, it->begin);
            guess.end = std::max(guess.end, it->end);
        }
        guess.from = std::min(guess.from, guess.begin);
    }
    join(guesses);
    // In front of a key that starts where a guess does: that has all of it.
    keys.insert(keys.begin(), guesses.begin(), guesses.end());
    std::ranges::inplace_merge(
        keys, keys.begin() + static_cast<std::ptrdiff_t>(guesses.size()), {}, &Span::begin);
    return keys;
}

} // namespace

Scrubber::Scrubber(std::span<const std::string> secrets, std::size_t shortest) {
    std::vector<std::string> texts; // for the start prefilter
    nodes_.emplace_back();
    for (const auto& configured : secrets) {
        // Without the line ends around it, as a file or a secret store may give it: what stands
        // between them is all there is to hide. And where a text or a chunk ends behind a return,
        // nothing tells whether it is a line end's.
        const auto begin = std::min(configured.find_first_not_of("\r\n"), configured.size());
        const auto value = std::string_view(configured)
                               .substr(begin, configured.find_last_not_of("\r\n") + 1 - begin);
        std::string secret;
        for (std::size_t i = 0; i < value.size(); ++i) {
            if (!is_return(value, i)) {
                secret += value[i];
            }
        }
        // They count as one letter of it, and the returns within it as none: a few letters in lines
        // of their own would be a key.
        if (!secret.empty() &&
            secret.size() + (value.size() < configured.size() ? 1 : 0) >= shortest) {
            add(secret, Pattern{.length = secret.size(), .kind = Kind::literal});
            // As a text may have it: with a return in front of each `\n`.
            const auto breaks = static_cast<std::size_t>(std::ranges::count(secret, '\n'));
            longest_ = std::max(longest_, secret.size() + breaks);
            over_lines_ = breaks > 0 ? std::max(over_lines_, secret.size() + breaks) : over_lines_;
            if (secret[1] == '\n') {
                texts.push_back(secret.substr(0, 1) + "\r");
            }
            texts.push_back(std::move(secret));
        }
    }
    for (const auto& shape : kKeyShapes) {
        texts.emplace_back(shape.prefix);
        add(shape.prefix,
            Pattern{.length = shape.prefix.size(),
                    .kind = Kind::shape,
                    .min_tail = shape.min_tail,
                    .mixed = shape.mixed});
    }
    for (const auto& param : kSignedParams) {
        for (const auto separator : kSeparators) {
            const auto text = std::string(separator) + std::string(param.text);
            add(text,
                Pattern{.length = text.size(),
                        .kind = Kind::shape,
                        .min_tail = param.min_value,
                        .mixed = true,
                        .param = true,
                        .shown = separator.size() + param.text.find('=') + 1});
        }
    }
    texts.emplace_back(kPemBegin);
    add(kPemBegin, Pattern{.length = kPemBegin.size(), .kind = Kind::pem});
    link();
    starts_ = simd::MultiLiteral(texts);
    param_starts_ = simd::MultiLiteral({kParamStarts.begin(), kParamStarts.end()});
}

void Scrubber::add(std::string_view text, Pattern pattern) {
    std::uint32_t node = 0;
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        auto next = child(node, byte);
        if (next == kNone) {
            next = static_cast<std::uint32_t>(nodes_.size());
            auto& edges = nodes_.at(node).next;
            edges.insert(std::ranges::lower_bound(edges, byte, {}, &Edge::first), Edge{byte, next});
            const auto depth = nodes_.at(node).depth + 1;
            nodes_.emplace_back().depth = depth;
        }
        node = next;
        if (pattern.kind == Kind::literal) {
            nodes_.at(node).starts_literal = true;
        }
    }
    auto& end = nodes_.at(node);
    if (pattern.kind == Kind::literal) {
        end.longest_literal = std::max(end.longest_literal, pattern.length);
    } else {
        end.specials.push_back(static_cast<std::uint32_t>(patterns_.size()));
    }
    patterns_.push_back(pattern);
    longest_ = std::max(longest_, text.size());
}

std::uint32_t Scrubber::child(std::uint32_t node, unsigned char byte) const {
    const auto& edges = nodes_.at(node).next;
    const auto it = std::ranges::lower_bound(edges, byte, {}, &Edge::first);
    return (it != edges.end() && it->first == byte) ? it->second : kNone;
}

// Breadth-first: fail links, the longest literal per state, links to shape/PEM states.
void Scrubber::link() {
    std::deque<std::uint32_t> queue;
    auto& root = nodes_.at(0);
    root.special_link = kNone;
    for (const auto& [byte, next] : root.next) {
        nodes_.at(next).fail = 0;
        queue.push_back(next);
    }
    while (!queue.empty()) {
        const auto node = queue.front();
        queue.pop_front();
        const auto fail = nodes_.at(node).fail;
        auto& here = nodes_.at(node);
        here.longest_literal = std::max(here.longest_literal, nodes_.at(fail).longest_literal);
        here.special_link = !here.specials.empty() ? node : nodes_.at(fail).special_link;
        for (const auto& [byte, next] : nodes_.at(node).next) {
            nodes_.at(next).fail = node == 0 ? 0 : step(fail, byte);
            queue.push_back(next);
        }
    }
}

std::uint32_t Scrubber::step(std::uint32_t node, unsigned char byte) const {
    while (true) {
        if (const auto next = child(node, byte); next != kNone) {
            return next;
        }
        if (node == 0) {
            return 0;
        }
        node = nodes_.at(node).fail;
    }
}

bool Scrubber::holds_literal(std::string_view text) const {
    std::uint32_t node = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (node != 0 && is_return(text, i)) {
            continue;
        }
        node = step(node, static_cast<unsigned char>(text[i]));
        if (nodes_.at(node).longest_literal > 0) {
            return true;
        }
    }
    return false;
}

std::size_t Scrubber::literal_prefix(std::string_view text) const {
    std::uint32_t node = 0;
    std::deque<std::size_t> returns;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (node != 0 && is_return(text, i)) {
            pass_return(returns, i, longest_);
            continue;
        }
        node = step(node, static_cast<unsigned char>(text[i]));
    }
    // The state is the longest suffix that is a prefix of any pattern; its fail chain holds the
    // shorter ones, longest first.
    for (; node != 0; node = nodes_.at(node).fail) {
        if (nodes_.at(node).starts_literal) {
            return text.size() - start_of(text.size() - 1, nodes_.at(node).depth, returns);
        }
    }
    return 0;
}

Scrubber::Found Scrubber::find(std::string_view text, char before) const {
    return search(text, before, Unclosed::to_the_end);
}

Scrubber::Found Scrubber::search(std::string_view text, char before, Unclosed unclosed) const {
    Found found;
    std::vector<Span> spans;
    std::size_t shape_until = 0; // a shape span already covers text before this
    std::size_t pem_until = 0;   // a PEM span already covers text before this
    Footers footers(text);
    const auto mark_open = [&](std::size_t from) {
        found.open_from = found.open ? std::min(found.open_from, from) : from;
        found.open = true;
    };

    TailRun key_tail(text, &is_tail);
    TailRun value(text, &is_value);
    auto next_start = starts_.find(text);
    auto next_param = param_starts_.find(text);

    std::uint32_t node = 0;
    std::deque<std::size_t> returns;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (node == 0) {
            // At the root no match is under way, and one can only start where a prefilter says a
            // pattern may (exact: every pattern start is a candidate).
            if (next_start < i) {
                next_start = starts_.find(text, i);
            }
            if (next_param < i) {
                next_param = param_starts_.find(text, i);
            }
            i = std::min(next_start, next_param);
            if (i == simd::kNpos) {
                break;
            }
        }
        if (node != 0 && is_return(text, i)) {
            pass_return(returns, i, longest_);
            continue;
        }
        node = step(node, static_cast<unsigned char>(text[i]));
        const auto& state = nodes_.at(node);
        if (state.longest_literal > 0) {
            // Shorter literals ending here lie inside this one.
            const auto begin = start_of(i, state.longest_literal, returns);
            spans.push_back(Span{.begin = begin, .end = i + 1, .from = begin});
        }
        for (auto at = state.special_link; at != kNone;
             at = at == 0 ? kNone : nodes_.at(nodes_.at(at).fail).special_link) {
            for (const auto id : nodes_.at(at).specials) {
                const auto& pattern = patterns_.at(id);
                const std::size_t begin = i + 1 - pattern.length;
                if (pattern.kind == Kind::shape) {
                    if (begin < shape_until) {
                        continue; // inside a redacted run: its tail ends where that one ends
                    }
                    // A shape starts a word: "task-…" holds "sk-" but is no key. A parameter
                    // starts with its separator.
                    if (!pattern.param && is_word(last_before(text.substr(0, begin), before))) {
                        continue;
                    }
                    auto& run = pattern.param ? value : key_tail;
                    const auto run_end = run.end_after(i + 1);
                    if (run_end == text.size()) {
                        mark_open(begin);
                    }
                    const auto tail = text.substr(i + 1, run_end - (i + 1));
                    if (tail.size() >= pattern.min_tail &&
                        (!pattern.mixed || run.mixed_after(i + 1) ||
                         (pattern.param && is_digest(tail)))) {
                        spans.push_back(
                            Span{.begin = begin + pattern.shown, .end = run_end, .from = begin});
                        shape_until = run_end;
                    }
                    continue;
                }
                // PEM: "-----BEGIN … PRIVATE KEY-----" through its "-----END …-----", even when a
                // key shape's tail swallowed the leading dashes.
                if (begin < pem_until) {
                    continue;
                }
                const auto header = text.substr(i + 1, kMaxPemHeader);
                const auto header_end = header.find(kPemDashes);
                if (header_end == std::string_view::npos) {
                    if (header.size() < kMaxPemHeader) {
                        mark_open(begin); // the header may still arrive
                    }
                    continue;
                }
                const auto label = header.substr(0, header_end);
                if (label.find("PRIVATE KEY") == std::string_view::npos) {
                    continue;
                }
                const auto body = i + 1 + header_end + kPemDashes.size();
                const bool by_body = unclosed != Unclosed::to_the_end;
                const bool by_line = unclosed == Unclosed::by_line;
                auto end = by_body ? footers.of(label, begin, body) : footers.any(body);
                const auto broken_off = by_body ? body_end(text.substr(0, end), body) : text.size();
                auto from = begin;
                // No long piece of one: known as a whole only. And nothing else is certain.
                if (by_body && (by_line || broken_off == body)) {
                    const auto near = begin - std::min(begin, kInFront);
                    const bool closed = end != std::string_view::npos;
                    const auto before_end = text.substr(0, closed ? text.rfind(kPemEnd, end) : end);
                    const auto between = before_end.substr(body);
                    auto start = closed ? wrapped_key(text.substr(near, begin - near), between)
                                        : std::nullopt;
                    if (by_line && closed && !start && only_base64(between)) {
                        start = begin - near;
                    }
                    if (!start) {
                        const auto own = before_end.substr(0, before_end.find(kPemBegin, body));
                        const auto on_line = by_line ? header_line_end(own, body) : body;
                        if (on_line > body) {
                            spans.push_back(Span{.begin = begin, .end = on_line, .from = begin});
                        } else {
                            found.named.push_back(Span{.begin = begin, .end = body, .from = begin});
                        }
                        const auto to = broken_off == body
                                            ? body
                                            : std::min(closed ? own.size() : broken_off,
                                                       begin + kLongestSecret);
                        for (const auto& [first, stop] : guessed(own, on_line, to, broken_off)) {
                            spans.push_back(
                                Span{.begin = first, .end = stop, .from = begin, .guess = true});
                        }
                        continue;
                    }
                    from = near + *start;
                }
                if (end == std::string_view::npos) {
                    end = broken_off;
                    if (!found.pem_open && std::ranges::none_of(text.substr(end), is_word)) {
                        found.pem_open = true;
                        found.pem_from = begin;
                    }
                }
                spans.push_back(Span{.begin = begin, .end = end, .from = from});
                pem_until = end;
            }
        }
    }

    found.spans = merged(std::move(spans));
    return found;
}

std::string Scrubber::scrub(std::string_view text, char before) const {
    return without(text, find(text, before));
}

std::string Scrubber::scrub_bodies(std::string_view text) const {
    return without(text, find_bodies(text));
}

Scrubber::Found Scrubber::find_bodies(std::string_view text) const {
    return search(text, '\0', Unclosed::by_body);
}

std::string Scrubber::scrub_lines(std::string_view text) const {
    return without(text, find_lines(text));
}

Scrubber::Found Scrubber::find_lines(std::string_view text) const {
    return search(text, '\0', Unclosed::by_line);
}

std::string Scrubber::without(std::string_view text, const Found& found, std::size_t from) {
    if (found.spans.empty() && found.named.empty()) {
        return std::string{text.substr(from)};
    }
    std::string out;
    out.reserve(text.size() - from);
    std::size_t at = from;
    const auto put = [&](const Span& span, std::string_view mark) {
        if (span.end > at) { // a key and a header may share bytes
            const auto begin = std::max(span.begin, at);
            out.append(text.substr(at, begin - at));
            out.append(mark);
            at = span.end;
        }
    };
    auto named = found.named.begin();
    for (const auto& span : found.spans) {
        for (; named != found.named.end() && named->begin < span.begin; ++named) {
            put(*named, kHeaderNamed);
        }
        put(span, kRedacted);
    }
    for (; named != found.named.end(); ++named) {
        put(*named, kHeaderNamed);
    }
    out.append(text.substr(at));
    return out;
}

std::size_t Scrubber::Found::in_front(std::size_t cut) const {
    for (const auto& span : std::views::reverse(spans)) {
        cut = !span.guess && span.from < cut && span.end > cut ? span.from : cut;
    }
    return cut;
}

std::size_t Scrubber::Found::behind(std::size_t cut) const {
    for (const auto& span : spans) {
        cut = !span.guess && span.from < cut && span.end > cut ? span.end : cut;
    }
    return cut;
}

void Scrubber::Found::add(std::vector<Span> more) {
    more.insert(more.end(), spans.begin(), spans.end());
    spans = merged(std::move(more));
}

std::string Scrubber::Found::marked(std::string_view text,
                                    std::size_t from,
                                    std::size_t to,
                                    std::size_t before) const {
    std::string out;
    std::size_t gone = 0; // where the last mark ends: what starts in front of that lost its start
    for (const auto& span : spans) {
        if (((span.guess && span.from < before) || span.from < gone) && span.end > from &&
            span.begin < to) {
            const auto begin = std::max(span.begin, from);
            const auto end = std::min(span.end, to);
            out.append(text.substr(from, begin - from));
            out.append(end - begin < kRedacted.size() ? "" : kRedacted);
            from = end;
            gone = end;
        }
    }
    return out.append(text.substr(from, to - from));
}

Scrubber::Around Scrubber::around(std::string_view text, std::size_t at, Unclosed unclosed) const {
    // A guess goes on with the key that it shares letters with, and starts with one.
    const auto reach = longest_secret(this) + (unclosed == Unclosed::by_line ? longest_ : 0);
    const auto from = at - std::min(at, reach);
    const auto to = at + std::min(text.size() - at, reach);
    return {.from = from,
            .to = to,
            .found = search(
                text.substr(from, to - from), last_before(text.substr(0, from), '\0'), unclosed)};
}

std::size_t Scrubber::cut_before(std::string_view text, std::size_t at, bool more) const {
    const auto [from, to, found] = around(text, at, Unclosed::by_body);
    auto cut = at - from;
    if (more && to == text.size()) {
        const auto part = text.substr(from);
        cut = std::min(cut, part.size() - literal_prefix(part));
        cut = found.open ? std::min(cut, found.open_from) : cut;
        cut = found.pem_open ? std::min(cut, found.pem_from) : cut;
    }
    return from + found.in_front(cut);
}

std::size_t Scrubber::cut_behind(std::string_view text, std::size_t at) const {
    return cut_behind(text, at, Unclosed::by_body);
}

Scrubber::Lines Scrubber::lines_before(std::string_view text, std::size_t at) const {
    const auto [from, to, found] = around(text, at, Unclosed::by_line);
    const auto part = text.substr(from);
    auto cut = found.in_front(at - from);
    const auto guess_at = [&found](std::size_t place) {
        return std::ranges::find_if(found.spans, [place](const Span& span) {
            return span.guess && span.from < place && span.end > place;
        });
    };
    auto guess = guess_at(cut);
    // The first letters of its line's end are known to nobody: that line is left out. It may start
    // in a key.
    while (guess != found.spans.end() && !part.substr(0, cut).ends_with('\n')) {
        cut = found.in_front(std::max(part.rfind('\n', cut - 1) + 1, guess->from)); // npos + 1: 0
        guess = guess_at(cut);
    }
    auto known = cut;
    if (guess != found.spans.end()) {
        known = guess->from;
        for (const auto& span : find_bodies(part.substr(0, cut)).spans) {
            known = span.begin <= guess->from ? std::max(known, span.end) : known;
        }
    }
    return {
        .text =
            std::string(text.substr(0, from + known)).append(found.marked(part, known, cut, cut)),
        .cut = from + cut};
}

Scrubber::Lines Scrubber::lines_behind(std::string_view text, std::size_t at) const {
    auto cut = cut_behind(text, at, Unclosed::by_line);
    if (cut > at && text.substr(cut).starts_with('\n')) {
        ++cut; // of the key's last line
    }
    const auto [from, to, found] = around(text, cut, Unclosed::by_line);
    return {.text = found.marked(text.substr(from), cut - from, to - from, cut - from)
                        .append(text.substr(to)),
            .cut = cut};
}

std::size_t Scrubber::cut_behind(std::string_view text, std::size_t at, Unclosed unclosed) const {
    while (at < text.size()) {
        const auto [from, to, found] = around(text, at, unclosed);
        const auto cut = from + found.behind(at - from);
        if (cut == at || cut < to) {
            return cut;
        }
        at = cut; // that one may go on behind what was searched
    }
    return at;
}

namespace {

const Scrubber& known_or_shapes(const Scrubber* known) {
    static const Scrubber kShapes{{}};
    return known != nullptr ? *known : kShapes;
}

} // namespace

std::size_t longest_secret(const Scrubber* known) {
    constexpr auto kPrivateKey = kLongestSecret + kInFront;
    return known != nullptr ? std::max(kPrivateKey, known->longest_pattern()) : kPrivateKey;
}

std::size_t reach_over_lines(std::string_view text, const Scrubber* known) {
    constexpr auto kWord = kPemBegin.substr(kPemDashes.size()); // rows of dashes are common
    if (text.contains(kWord)) {
        return longest_secret(known);
    }
    return known != nullptr ? known->over_lines() : 0;
}

std::string_view
first_bytes(std::string_view text, std::size_t max, const Scrubber* known, bool more) {
    if (text.size() <= max && !more) {
        return text;
    }
    return text.substr(0,
                       known_or_shapes(known).cut_before(text, simd::utf8_floor(text, max), more));
}

namespace {

// Where the last bytes of a longer text start, `max` at most, at a whole character.
std::size_t start_of_last(std::string_view text, std::size_t max) {
    auto at = text.size() - max;
    while (at < text.size() && (static_cast<unsigned char>(text[at]) & 0xC0U) == 0x80U) {
        ++at;
    }
    return at;
}

} // namespace

std::string_view last_bytes(std::string_view text, std::size_t max, const Scrubber* known) {
    return text.size() <= max
               ? text
               : text.substr(known_or_shapes(known).cut_behind(text, start_of_last(text, max)));
}

Scrubber::Lines first_lines(std::string_view text, std::size_t max, const Scrubber* known) {
    return text.size() <= max
               ? Scrubber::Lines{.text = std::string(text), .cut = text.size()}
               : known_or_shapes(known).lines_before(text, simd::utf8_floor(text, max));
}

Scrubber::Lines last_lines(std::string_view text, std::size_t max, const Scrubber* known) {
    return text.size() <= max ? Scrubber::Lines{.text = std::string(text)}
                              : known_or_shapes(known).lines_behind(text, start_of_last(text, max));
}

std::string scrubbed(std::string_view text, const Scrubber* known) {
    return known_or_shapes(known).scrub_bodies(text);
}

std::string scrubbed_lines(std::string_view text, const Scrubber* known) {
    return known_or_shapes(known).scrub_lines(text);
}

std::uint64_t bytes_searched() noexcept {
    return searched().load(std::memory_order_relaxed);
}

Scrubber::Found secrets_in(std::string_view text, const Scrubber* known) {
    searched().fetch_add(text.size(), std::memory_order_relaxed);
    return known_or_shapes(known).find_bodies(text);
}

Scrubber::Found secrets_in_lines(std::string_view text, const Scrubber* known) {
    searched().fetch_add(text.size(), std::memory_order_relaxed);
    return known_or_shapes(known).find_lines(text);
}

std::string_view mark_in(std::string_view text) {
    searched().fetch_add(text.size(), std::memory_order_relaxed);
    return text.contains(kRedacted)      ? kRedacted
           : text.contains(kHeaderNamed) ? kHeaderNamed
                                         : std::string_view();
}

namespace {

// `at`, or where the mark starts that a cut there would go through.
std::size_t before_mark(std::string_view text, std::size_t at) {
    for (const auto mark : {kRedacted, kHeaderNamed}) {
        const auto from = at - std::min(at, mark.size() - 1);
        const auto found = text.substr(from, at - from + mark.size() - 1).find(mark);
        at = found == std::string_view::npos ? at : from + found;
    }
    return at;
}

} // namespace

std::string_view first_marked(std::string_view text, std::size_t max) {
    return text.size() <= max ? text
                              : text.substr(0, before_mark(text, simd::utf8_floor(text, max)));
}

std::string_view last_marked(std::string_view text, std::size_t max) {
    return text.size() <= max ? text : text.substr(before_mark(text, start_of_last(text, max)));
}

std::optional<std::int64_t> number_behind(std::string_view text, std::string_view phrase) {
    const auto at = text.find(phrase);
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    auto rest = text.substr(at + phrase.size());
    rest.remove_prefix(std::min(rest.size(), rest.find_first_not_of(' ')));
    std::int64_t number = 0;
    const auto read = std::from_chars(rest.data(), rest.data() + rest.size(), number);
    return read.ec == std::errc{} ? std::optional(number) : std::nullopt;
}

Said::Said(std::string words, std::size_t max, const Scrubber* known)
    : words_(std::move(words)), shown_(scrubbed_lines(last_bytes(words_, max, known), known)) {
    words_.erase(0, words_.size() - std::min(words_.size(), max));
}

Said Said::lower() const {
    Said out = *this;
    for (auto* text : {&out.words_, &out.shown_}) {
        std::ranges::transform(*text, text->begin(), [](char c) {
            return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        });
    }
    return out;
}

std::optional<std::int64_t> Said::number_behind(std::string_view phrase) const {
    return config::number_behind(words_, phrase);
}

void Said::add(std::string_view own) {
    words_ += own;
    shown_ += own;
}

bool holds_each(std::string_view text, const std::map<std::string, std::size_t>& keys) {
    // Aho–Corasick over the keys.
    struct Node {
        std::uint32_t child = 0; // the first one, and the next one of the same parent; 0: none
        std::uint32_t sibling = 0;
        std::uint32_t fail = 0;
        std::uint32_t key = 0;     // the one that ends here, counted from 1; 0: none
        std::uint32_t shorter = 0; // where the longest key ends that is behind this in every text
        char letter = 0;
    };

    struct Count {
        std::size_t size = 0;
        std::size_t end = 0;   // of the last place that was counted
        std::int64_t more = 0; // places that the text has, less those that the keys have
    };

    std::vector<Node> nodes(1);
    const auto child = [&nodes](std::uint32_t at, char letter) {
        auto next = nodes[at].child;
        while (next != 0 && nodes[next].letter != letter) {
            next = nodes[next].sibling;
        }
        return next;
    };
    const auto step = [&nodes, &child](std::uint32_t at, char letter) {
        auto next = child(at, letter);
        while (next == 0 && at != 0) {
            at = nodes[at].fail;
            next = child(at, letter);
        }
        return next;
    };
    std::vector<Count> counts;
    for (const auto& [key, times] : keys) {
        std::uint32_t at = 0;
        for (const char letter : key) {
            auto next = child(at, letter);
            if (next == 0) {
                next = static_cast<std::uint32_t>(nodes.size());
                nodes.push_back({.sibling = nodes[at].child, .letter = letter});
                nodes[at].child = next;
            }
            at = next;
        }
        counts.push_back({.size = key.size()});
        nodes[at].key = static_cast<std::uint32_t>(counts.size());
    }
    std::vector<std::uint32_t> order{0}; // breadth first: what a node falls back to is in front
    for (std::size_t i = 0; i < order.size(); ++i) {
        const auto at = order[i];
        for (auto next = nodes[at].child; next != 0; next = nodes[next].sibling) {
            const auto fail = at == 0 ? 0 : step(nodes[at].fail, nodes[next].letter);
            nodes[next].fail = fail;
            nodes[next].shorter = nodes[fail].key != 0 ? fail : nodes[fail].shorter;
            order.push_back(next);
        }
    }
    std::size_t behind = 0; // the letters of all texts so far, so no place is in two of them
    const auto count = [&](std::string_view over, std::int64_t times) {
        std::uint32_t at = 0;
        std::size_t hits = 0;
        for (const char letter : over) {
            ++behind;
            at = step(at, letter);
            for (auto end = nodes[at].key != 0 ? at : nodes[at].shorter; end != 0;
                 end = nodes[end].shorter) {
                ++hits;
                // The leftmost place first leaves the most room, as all of a key are of one size.
                auto& key = counts[nodes[end].key - 1];
                if (behind - key.size >= key.end) {
                    key.more += times;
                    key.end = behind;
                }
            }
        }
        searched().fetch_add(over.size() + hits, std::memory_order_relaxed);
    };
    count(text, 1);
    for (const auto& [key, times] : keys) {
        count(key, -static_cast<std::int64_t>(times));
    }
    return std::ranges::all_of(counts, [](const Count& key) { return key.more >= 0; });
}

namespace {

// `cut`, or the start of the UTF-8 character it would split (or that is still arriving at the end
// of `text`). Bytes that cannot become a character hold nothing back, so it moves 3 bytes at most.
std::size_t character_start(std::string_view text, std::size_t cut) {
    for (std::size_t back = 1; back <= std::min<std::size_t>(cut, 3); ++back) {
        const auto byte = static_cast<unsigned char>(text[cut - back]);
        if ((byte & 0xC0U) == 0x80U) {
            continue; // a continuation byte: its lead is further back
        }
        const std::size_t length = byte >= 0xF0U ? 4 : byte >= 0xE0U ? 3 : byte >= 0xC0U ? 2 : 1;
        return length > back ? cut - back : cut;
    }
    return cut;
}

} // namespace

std::string ScrubStream::push(std::string_view chunk) {
    pending_.append(chunk);
    return drain(false);
}

std::string ScrubStream::finish() {
    return drain(true);
}

std::size_t ScrubStream::unseen_from(const Scrubber::Found& found, std::size_t at) const {
    // Everything from `at` is about to be dropped unseen, so a configured key that started
    // before it and would end in it can never be matched: redact its start too.
    auto from = at - scrubber_->literal_prefix(std::string_view{pending_}.substr(0, at));
    for (const auto& span : found.spans) {
        if (span.begin < from && span.end > from) {
            from = span.begin; // never cut a span in half
        }
    }
    return from;
}

void ScrubStream::emit(std::size_t n, std::string& out) {
    if (n == 0) {
        return;
    }
    const auto part = std::string_view{pending_}.substr(0, n);
    out += scrubber_->scrub(part, before_);
    before_ = last_before(part, before_);
    pending_.erase(0, n);
}

std::string ScrubStream::drain(bool final) {
    std::string out;
    while (true) {
        if (mode_ == Mode::pem_body) {
            // Drop the key body; keep only what could be its END line (bounded, so a body that
            // never closes is never retained).
            const auto end_marker = pending_.find(kPemEnd);
            if (end_marker == std::string::npos) {
                const auto keep = final ? 0 : std::min(pending_.size(), kPemEnd.size() - 1);
                pending_.erase(0, pending_.size() - keep);
                return out;
            }
            const auto close = pending_.find(kPemDashes, end_marker + kPemEnd.size());
            if (close != std::string::npos && close - end_marker <= kMaxPemHeader) {
                pending_.erase(0, close + kPemDashes.size());
                before_ = '-';
                mode_ = Mode::text;
                continue;
            }
            if (close == std::string::npos && pending_.size() - end_marker <= kMaxPemHeader &&
                !final) {
                pending_.erase(0, end_marker); // the footer may still be arriving
                return out;
            }
            pending_.erase(0, end_marker + kPemEnd.size()); // not a footer: keep looking
            continue;
        }
        if (mode_ == Mode::key_tail) {
            // The rest of a key shape that outgrew the hold: drop it, not a byte is shown. Only a
            // real delimiter ends it, or a PEM header ("-----BEGIN "), which must still be seen.
            std::size_t at = 0;
            bool wait_for_more = false;
            while (at < pending_.size() && is_tail(pending_[at])) {
                if (pending_[at] == '-') {
                    const auto rest = std::string_view{pending_}.substr(at, kPemBegin.size());
                    if (rest == kPemBegin) {
                        break;
                    }
                    if (!final && at + rest.size() == pending_.size() &&
                        kPemBegin.starts_with(rest)) {
                        wait_for_more = true; // maybe the start of "-----BEGIN "
                        break;
                    }
                }
                ++at;
            }
            pending_.erase(0, at);
            if (pending_.empty() || wait_for_more) {
                return out; // still in the tail
            }
            mode_ = Mode::text;
            continue;
        }
        if (final) {
            emit(pending_.size(), out);
            return out;
        }

        const auto found = scrubber_->find(pending_, before_);
        if (found.pem_open) {
            // A private key header: show the redaction now, drop the body as it streams in.
            const auto from = unseen_from(found, found.pem_from);
            emit(from, out);
            out.append(kRedacted);
            // The body loop finds its END, even half of one.
            pending_.erase(0, found.pem_from - from + kPemBegin.size());
            mode_ = Mode::pem_body;
            continue;
        }
        // A literal or shape prefix may be cut in half at the end of the chunk; a complete span
        // is never cut in half.
        const auto hold = scrubber_->longest_pattern() - 1;
        std::size_t cut = pending_.size() > hold ? pending_.size() - hold : 0;
        if (found.open) {
            cut = std::min(cut, found.open_from);
        }
        cut = found.in_front(character_start(pending_, cut));
        // Only an unfinished key shape holds without bound; a held literal is at most `hold`, and
        // a complete span crossing the cut is at most its own length.
        if (found.open && pending_.size() - cut > std::max(kMaxHold, hold)) {
            if (!found.spans.empty() && found.spans.back().end == pending_.size()) {
                // A key shape too long to hold: redact what is here, drop the rest of its tail.
                emit(unseen_from(found, found.spans.back().begin), out);
                out.append(kRedacted);
                before_ = pending_.back();
                pending_.clear();
                mode_ = Mode::key_tail;
                return out;
            }
            // Not (yet) a key: let it go, but never the last `hold` bytes.
            cut = found.in_front(character_start(pending_, pending_.size() - hold));
        }
        emit(cut, out);
        return out;
    }
}

} // namespace lol::config
