#include "lol/ui/highlight.hpp"

#include <algorithm>
#include <charconv>

namespace lol::ui {

namespace {

// A language a line, its fields split by `|`:
//   names | what opens a comment to the line's end | a comment over lines | quotes | options |
//   words
// Options: `1` numbers · `'` one character between single quotes, no string (a Rust lifetime, an
// apostrophe) · `t` three quotes open a string over lines · `*` so does a backtick · `#` a line
// that starts with one is for the preprocessor · `@` marks a word (a decorator) · `i` the words in
// any case · `:` a string before a colon is a key, not a value · `<` names of tags · `w` words
// stand between spaces (a shell's `--in` and `do.txt` are none).
// One literal: no pointers, so no relocations, and nothing is built before a block needs it.
constexpr std::string_view kLanguages =
    R"(c cc cpp cxx c++ h hh hpp hxx objc objective-c|//|/* */|"'|1'#|alignas auto bool break case catch char class co_await co_return co_yield concept const consteval constexpr constinit continue decltype default delete do double else enum explicit extern false final float for friend goto if inline int long mutable namespace new noexcept nullptr operator override private protected public requires return short signed sizeof static static_assert static_cast struct switch template this throw true try typedef typename union unsigned using virtual void volatile while
js jsx mjs cjs javascript ts tsx mts cts typescript|//|/* */|"'`|1*@|any as async await boolean break case catch class const continue debugger declare default delete do else enum export extends false finally for from function if implements import in infer instanceof interface keyof let namespace never new null of private protected public readonly return satisfies static super switch this throw true try type typeof undefined unknown var void while yield
py python python3 pyi|#||"'|1t@|and as assert async await break case class continue def del elif else except False finally for from global if import in is lambda match None nonlocal not or pass raise return self True try while with yield
go golang|//|/* */|"`'|1'*|any bool break byte case chan const continue default defer else error fallthrough false float64 for func go goto if import int int64 interface iota map nil package range return rune select string struct switch true type uint64 var
rs rust|//|/* */|"'|1'|as async await bool break const continue crate dyn else enum extern false fn for if impl in let loop match mod move mut pub ref return self Self static str String struct super trait true type u8 u32 u64 i32 i64 f64 unsafe use usize where while
java kt kts kotlin scala|//|/* */|"'|1't@|abstract as assert boolean break by case catch char class companion const continue data def default do double else enum extends false final finally float for fun if implements import in init instanceof int interface internal is lateinit lazy long match new null object open override package private protected public record return sealed short static super suspend switch synchronized this throw throws trait true try typealias val var void when while with yield
cs csharp c#|//|/* */|"'|1'#|abstract async await base bool break byte case catch char class const continue decimal default delegate do double else enum event explicit false finally float for foreach get if in int interface internal is lock long namespace new null object out override params private protected public readonly record ref return sealed set static string struct switch this throw true try typeof using var virtual void where while yield
swift|//|/* */|"|1t@|as associatedtype async await break case catch class continue default defer deinit do else enum extension false fileprivate for func guard if import in init inout internal is let nil open override private protocol public repeat rethrows return self Self some static struct subscript super switch throw throws true try typealias var weak where while
php|// #|/* */|"'|1|abstract array as break case catch class const continue default do echo else elseif extends false final finally fn for foreach function global if implements instanceof interface isset match namespace new null private protected public readonly return static switch throw trait true try unset use while yield
rb ruby|#||"'`|1|alias and attr_accessor attr_reader begin break case class def do else elsif end ensure extend false for if in include module next nil not or private raise redo require require_relative rescue retry return self super then true undef unless until when while yield
sh bash zsh ksh shell|#||"'|w|case do done elif else esac exit export fi for function if in local return shift source then trap until while
json jsonc json5 jsonl|//|/* */|"|1:|true false null
yaml yml|#||"'|1w|true false null
toml ini cfg conf|# ;||"'|1tw|true false
sql psql mysql sqlite postgres postgresql|--|/* */|'"|1i|add all alter and as asc begin between by cascade case check column commit constraint create cross default delete desc distinct drop else end exists foreign from full function group having if in index inner insert into is join key left like limit not null offset on or order outer primary references returning right rollback select set table then transaction trigger union unique update using values view when where with
css scss less||/* */|"'|1@|
html xml svg vue svelte||<!-- -->|"'|<|
lua|--|--[[ ]]|"'|1|and break do else elseif end false for function goto if in local nil not or repeat return then true until while
dockerfile docker containerfile|#||"'|w|ADD ARG AS CMD COPY ENTRYPOINT ENV EXPOSE FROM HEALTHCHECK LABEL RUN SHELL USER VOLUME WORKDIR
make makefile mk|#||"'|w|define else endef endif export ifdef ifeq ifndef ifneq include
cmake|#||"|1|break else elseif endforeach endfunction endif endmacro endwhile foreach function if include macro return set while OFF ON
tf hcl terraform|# //|/* */|"|1|data false for if in locals module null output provider resource terraform true variable
)";

// The part of `s` before `at`, which goes with the separator.
std::string_view take(std::string_view& s, char at) {
    const auto end = std::min(s.find(at), s.size());
    const auto part = s.substr(0, end);
    s.remove_prefix(std::min(end + 1, s.size()));
    return part;
}

bool holds_word(std::string_view words, std::string_view word) {
    for (auto at = words.find(word); at != std::string_view::npos; at = words.find(word, at + 1)) {
        const auto end = at + word.size();
        if ((at == 0 || words[at - 1] == ' ') && (end == words.size() || words[end] == ' ')) {
            return true;
        }
    }
    return false;
}

// The rest of the table's line whose names hold `name`.
std::string_view row_of(std::string_view name) {
    for (auto rest = kLanguages; !rest.empty() && !name.empty();) {
        auto row = take(rest, '\n');
        if (holds_word(take(row, '|'), name)) {
            return row;
        }
    }
    return {};
}

std::string lower(std::string_view s) {
    std::string out{s};
    std::ranges::transform(out, out.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    });
    return out;
}

constexpr std::size_t kWordMax = 16; // no keyword is longer

std::size_t hash(std::string_view word) {
    const auto byte = [](char c) {
        return static_cast<std::size_t>(static_cast<unsigned char>(c));
    };
    return ((byte(word.front()) * 7) + (byte(word.back()) * 31) + (word.size() * 53)) % 256;
}

// `12,3` of a hunk header: how many lines it says, one when it does not say.
std::size_t hunk_lines(std::string_view s, char sign) {
    const auto at = s.find(sign);
    if (at == std::string_view::npos) {
        return 0;
    }
    s.remove_prefix(at + 1);
    s = s.substr(0, s.find(' '));
    const auto comma = s.find(',');
    if (comma == std::string_view::npos) {
        return 1;
    }
    s.remove_prefix(comma + 1);
    std::size_t n = 0;
    return std::from_chars(s.data(), s.data() + s.size(), n).ec == std::errc{} ? n : 0;
}

bool opens_diff(std::string_view s) {
    return s.starts_with("diff --git ") || s.starts_with("@@ -") || s.starts_with("--- a/");
}

} // namespace

Highlighter::Highlighter(std::string_view info, const Style& style) : style_(style) {
    if (!style_.color) {
        return;
    }
    const auto start = info.find_first_not_of(" \t");
    info.remove_prefix(std::min(start, info.size()));
    const auto word = lower(info.substr(0, info.find_first_of(" \t")));
    if (word.empty()) {
        kind_ = Kind::unknown;
        return;
    }
    const auto name = std::string_view{word}.substr(0, word.find_first_of(",{:"));
    if (name == "diff" || name == "patch") {
        kind_ = Kind::diff;
        return;
    }
    auto row = row_of(name);
    if (const auto dot = word.rfind('.'); row.empty() && dot != std::string::npos) {
        row = row_of(std::string_view{word}.substr(dot + 1)); // a file's name for a language
    }
    if (row.empty()) {
        return;
    }
    kind_ = Kind::code;
    language_.comments = take(row, '|');
    language_.block_close = take(row, '|');
    language_.block_open = take(language_.block_close, ' ');
    language_.quotes = take(row, '|');
    language_.options = take(row, '|');
    language_.keywords = row;

    const auto mark = [this](std::string_view chars, At what) {
        for (const char c : chars) {
            at_.at(static_cast<unsigned char>(c)) = what;
        }
    };
    for (std::size_t c = 0; c < at_.size(); ++c) {
        const bool letter =
            (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80;
        at_.at(c) = letter ? At::word : c >= '0' && c <= '9' ? At::digit : At::skip;
    }
    mark(language_.quotes, At::quote);
    mark("\\", At::mark);
    mark(language_.block_open.substr(0, 1), At::mark);
    for (const char option : {'#', '@', '<'}) {
        mark(language_.has(option) ? std::string_view{&option, 1} : std::string_view{}, At::mark);
    }
    for (auto rest = language_.comments; !rest.empty();) {
        mark(take(rest, ' ').substr(0, 1), At::mark);
    }
    for (auto rest = language_.keywords; !rest.empty();) {
        hashes_.set(hash(take(rest, ' ')));
    }
}

std::string Highlighter::line(std::string_view text) {
    if (kind_ == Kind::unknown) {
        kind_ = opens_diff(text) ? Kind::diff : Kind::plain;
    }
    switch (kind_) {
    case Kind::diff:
        return diff_line(text);
    case Kind::code:
        return code_line(text);
    case Kind::unknown:
    case Kind::plain:
        break;
    }
    return std::string{text};
}

std::string Highlighter::diff_line(std::string_view s) {
    if (s.starts_with("@@")) {
        old_left_ = hunk_lines(s, '-');
        new_left_ = hunk_lines(s, '+');
        return style_.paint(Tone::dim, s);
    }
    if (old_left_ == 0 && new_left_ == 0) {
        if (s.starts_with("+++ ")) { // the file it is about
            return style_.paint(Tone::bold, s);
        }
        if (s.starts_with("--- ") || s.starts_with("diff ") || s.starts_with("index ")) {
            return style_.paint(Tone::dim, s);
        }
    }
    const char sign = s.empty() ? ' ' : s.front();
    if (sign != '+' && sign != '\\' && old_left_ > 0) {
        --old_left_;
    }
    if (sign != '-' && sign != '\\' && new_left_ > 0) {
        --new_left_;
    }
    return sign == '+'   ? style_.paint(Tone::green, s)
           : sign == '-' ? style_.paint(Tone::red, s)
                         : std::string{s};
}

bool Highlighter::keyword(std::string_view word) const {
    if (word.size() > kWordMax) {
        return false;
    }
    if (language_.has('i')) {
        const auto same = lower(word); // short: in the string itself
        return hashes_.test(hash(same)) && holds_word(language_.keywords, same);
    }
    return hashes_.test(hash(word)) && holds_word(language_.keywords, word);
}

std::size_t Highlighter::close(std::string_view s, std::size_t i) {
    for (auto at = s.find(closing_, i); at != std::string_view::npos;
         at = s.find(closing_, at + 1)) {
        auto slash = at;
        while (open_tone_ != Tone::dim && slash > i && s[slash - 1] == '\\') {
            --slash;
        }
        if ((at - slash) % 2 == 0) {
            const auto end = at + closing_.size();
            closing_ = {};
            return end;
        }
    }
    return s.size();
}

std::size_t Highlighter::comment_end(std::string_view s, std::size_t i) {
    const auto rest = s.substr(i);
    if (!language_.block_open.empty() && rest.starts_with(language_.block_open)) {
        closing_ = language_.block_close;
        open_tone_ = Tone::dim;
        return close(s, i + language_.block_open.size());
    }
    for (auto left = language_.comments; !left.empty();) {
        const auto opens = take(left, ' ');
        if (!rest.starts_with(opens)) {
            continue;
        }
        // `$#`, `a#b` and PHP's `#[Route]` are no comments.
        const bool apart = i == 0 || s[i - 1] == ' ';
        return opens.size() > 1 || (apart && !rest.starts_with("#[")) ? s.size() : i;
    }
    return i;
}

std::size_t Highlighter::string_end(std::string_view s, std::size_t i) {
    // After a word it is an apostrophe, unless the word is a prefix (`f"…"`, `u8'…'`).
    auto from = i;
    while (from > 0 && i - from < 3 &&
           (at_.at(static_cast<unsigned char>(s[from - 1])) == At::word ||
            at_.at(static_cast<unsigned char>(s[from - 1])) == At::digit)) {
        --from;
    }
    const auto prefix = s.substr(from, i - from);
    if (prefix.size() > 2 || prefix.find_first_not_of("rbfuRBFUL8") != std::string_view::npos) {
        return i;
    }
    const char quote = s[i];
    const auto rest = s.substr(i);
    const bool triple =
        language_.has('t') && (rest.starts_with("\"\"\"") || rest.starts_with("'''"));
    if (triple || (quote == '`' && language_.has('*'))) {
        closing_ = quote == '`' ? "`" : quote == '"' ? "\"\"\"" : "'''";
        open_tone_ = Tone::green;
        return close(s, i + closing_.size());
    }
    if (quote == '\'' && language_.has('\'')) {
        std::size_t end = 2;
        if (rest.starts_with("'\\")) {
            end = std::max<std::size_t>(rest.find('\'', 3), 3); // `'\''`, `'\u{1F600}'`
        } else {
            while (end < rest.size() && (static_cast<unsigned char>(rest[end]) & 0xC0U) == 0x80U) {
                ++end; // the rest of one character
            }
        }
        return end < rest.size() && end <= kWordMax && rest[end] == '\'' ? i + end + 1 : i;
    }
    for (auto j = i + 1; j < s.size(); ++j) {
        if (s[j] == '\\') {
            ++j;
        } else if (s[j] == quote) {
            return j + 1;
        }
    }
    return i; // no one closes it: not a string, or one this lexer cannot read
}

std::string Highlighter::code_line(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 64);
    std::size_t written = 0;
    const auto paint = [&](Tone tone, std::size_t from, std::size_t to) {
        out += s.substr(written, from - written);
        out += style_.on(tone);
        out += s.substr(from, to - from);
        out += style_.off(tone);
        written = to;
        return to;
    };
    const auto at = [&](std::size_t i) {
        return i < s.size() ? at_.at(static_cast<unsigned char>(s[i])) : At::skip;
    };
    const auto word_end = [&](std::size_t i) {
        while (at(i) == At::word || at(i) == At::digit) {
            ++i;
        }
        return i;
    };
    // Whether what stands at [from, to) is a word of its own, not a part of a name.
    const auto apart = [&](std::size_t from, std::size_t to) {
        const auto joins =
            language_.has('w') ? std::string_view{"-./$@:=~%"} : std::string_view{".$"};
        return (from == 0 || !joins.contains(s[from - 1])) &&
               (!language_.has('w') || to == s.size() || !joins.contains(s[to]));
    };

    std::size_t i = 0;
    if (!closing_.empty() && !s.empty()) { // an earlier line opened it
        const auto tone = open_tone_;
        i = paint(tone, 0, close(s, 0));
    }
    while (i < s.size()) {
        switch (at(i)) {
        case At::skip:
            ++i;
            break;
        case At::word: {
            const auto end = word_end(i);
            i = apart(i, end) && keyword(s.substr(i, end - i)) ? paint(Tone::magenta, i, end) : end;
            break;
        }
        case At::digit: {
            auto end = word_end(i);
            while (end < s.size() && (s[end] == '.' || (s[end] == '\'' && language_.has('\''))) &&
                   at(end + 1) == At::digit) {
                end = word_end(end + 1);
            }
            i = language_.has('1') && apart(i, end) ? paint(Tone::cyan, i, end) : end;
            break;
        }
        case At::quote: {
            const auto end = string_end(s, i);
            const auto after = std::min(s.find_first_not_of(' ', end), s.size());
            const bool key = language_.has(':') && after < s.size() && s[after] == ':';
            i = end == i ? i + 1 : key ? end : paint(Tone::green, i, end);
            break;
        }
        case At::mark: {
            if (const auto end = comment_end(s, i); end > i) {
                i = paint(Tone::dim, i, end);
                break;
            }
            const char c = s[i];
            const auto name = c == '<' && i + 1 < s.size() && s[i + 1] == '/' ? i + 2 : i + 1;
            const bool first = s.find_first_not_of(' ') == i;
            if (c == '\\') {
                i += 2; // `\"` opens nothing
            } else if (const auto end = word_end(name);
                       at(name) == At::word && language_.has(c) && (c != '#' || first)) {
                i = paint(Tone::magenta, c == '<' ? name : i, end);
            } else {
                i = name;
            }
            break;
        }
        }
    }
    out += s.substr(std::min(written, s.size()));
    return out;
}

} // namespace lol::ui
