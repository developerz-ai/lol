#include "lol/guards/shell.hpp"

#include "lol/guards/guards.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::guards {

namespace {

// The character that the escape at text[i] of a `$'…'` stands for, `i` on its last one; nullopt: a
// backslash that bash leaves as it is, or a character by its Unicode number.
std::optional<char> escaped(std::string_view text, std::size_t& i) {
    static constexpr std::string_view kLetters = "abeEfnrtv\\'\"?";
    static constexpr std::string_view kMeant = "\a\b\x1b\x1b\f\n\r\t\v\\'\"?";
    const auto rest = text.substr(i + 1);
    if (const auto at = kLetters.find(rest.substr(0, 1)); !rest.empty() && at != rest.npos) {
        ++i;
        return kMeant[at];
    }
    const bool hex = rest.starts_with('x');
    const auto digits = hex ? rest.substr(1, 2) : rest.substr(0, 3);
    unsigned code = 0;
    const auto* const end =
        std::from_chars(digits.data(), digits.data() + digits.size(), code, hex ? 16 : 8).ptr;
    if (end == digits.data()) {
        return std::nullopt;
    }
    i += static_cast<std::size_t>(end - rest.data());
    return static_cast<char>(code);
}

} // namespace

std::size_t ansi_end(std::string_view text, std::size_t i, std::string* said) {
    for (i += 2; i < text.size() && text[i] != '\''; ++i) {
        const char c = text[i] == '\\' ? escaped(text, i).value_or('\\') : text[i];
        if (said != nullptr) {
            said->push_back(c);
        }
    }
    return std::min(i, text.size());
}

namespace {

// The delimiter of a here-document opened at text[i] ("<<WORD", "<<-'WORD'"), and where it ends.
struct Heredoc {
    std::string delimiter;
    bool strip_tabs = false;
    bool literal = false; // a quoted delimiter: the shell expands nothing in the body
};

// Reads "<<[-]WORD" at text[i] (i points at the first '<'); advances i past WORD.
std::optional<Heredoc> heredoc_at(std::string_view text, std::size_t& i) {
    if (text.substr(i, 2) != "<<" || text.substr(i, 3) == "<<<") {
        return std::nullopt;
    }
    std::size_t j = i + 2;
    Heredoc h;
    if (j < text.size() && text[j] == '-') {
        h.strip_tabs = true;
        ++j;
    }
    while (j < text.size() && (text[j] == ' ' || text[j] == '\t')) {
        ++j;
    }
    char quote = 0;
    for (; j < text.size(); ++j) {
        const char c = text[j];
        if (quote != 0) {
            if (c == quote) {
                quote = 0;
            } else {
                h.delimiter.push_back(c);
            }
        } else if (c == '\'' || c == '"') {
            quote = c;
            h.literal = true;
        } else if (c == '$' && std::string_view("'\"").contains(text.substr(j + 1, 1))) {
            continue; // `<<$'EOF'`
        } else if (c == '\\') {
            h.literal = true;
            continue;
        } else if (std::string_view(" \t\n;&|<>()").contains(c)) {
            break;
        } else {
            h.delimiter.push_back(c);
        }
    }
    if (h.delimiter.empty()) {
        return std::nullopt;
    }
    i = j - 1;
    return h;
}

struct HeredocEnd {
    std::size_t past = 0; // just behind the body, its delimiter line included
    bool found = false;   // false: no such line, the body runs to the end of the text
};

// Where the body of `h` that starts at text[from] ends: at a line equal to the delimiter, unless
// the shell joins it to the line before (`\` at its end; not with a quoted delimiter).
HeredocEnd heredoc_end(std::string_view text, std::size_t from, const Heredoc& h) {
    bool joined = false;
    while (from < text.size()) {
        const auto nl = text.find('\n', from);
        auto line = text.substr(from, nl == std::string_view::npos ? text.npos : nl - from);
        if (h.strip_tabs) {
            while (line.starts_with('\t')) {
                line.remove_prefix(1);
            }
        }
        from = nl == std::string_view::npos ? text.size() : nl + 1;
        if (line == h.delimiter && !joined) {
            return {.past = from, .found = true};
        }
        const auto kept = line.find_last_not_of('\\') + 1; // npos + 1 is 0
        joined = !h.literal && (line.size() - kept) % 2 == 1;
    }
    return {.past = from};
}

// True where an unquoted or double-quoted `$(…)`, `${…}`, `$name` or backtick starts.
bool expansion_at(std::string_view text, std::size_t i) {
    if (text[i] == '`') {
        return true;
    }
    if (text[i] != '$' || i + 1 >= text.size()) {
        return false;
    }
    const char next = text[i + 1];
    return next == '(' || next == '{' || next == '_' ||
           std::isalpha(static_cast<unsigned char>(next)) != 0;
}

// Where `$((1<<3))` or `((x<<=3))` at text[i] ends, on its last `)`; nullopt: it is none (`$((cd a;
// ls) | wc)`).
std::optional<std::size_t> arithmetic_end(std::string_view text, std::size_t i) {
    constexpr std::string_view kOpen = "((";
    constexpr std::size_t kLongest = 512;
    text = text.substr(0, i + kLongest);
    i += text.substr(i).starts_with('$') ? 1U : 0U;
    if (!text.substr(i).starts_with(kOpen)) {
        return std::nullopt;
    }
    int depth = 2;
    for (auto k = i + kOpen.size(); k + 1 < text.size(); ++k) {
        depth += text[k] == '(' ? 1 : text[k] == ')' ? -1 : 0;
        if (depth == 1) {
            return text[k + 1] == ')' ? std::optional(k + 1) : std::nullopt;
        }
    }
    return std::nullopt;
}

bool substitution_at(std::string_view text, std::size_t i) {
    return text[i] == '`' || text.substr(i).starts_with("$(");
}

std::optional<std::size_t> substitution_end(std::string_view text, std::size_t i, int depth = 0);

// The closing quote of the quoted text that starts at text[i]; the end of `text` when there is
// none.
std::size_t quote_end(std::string_view text, std::size_t i, int depth) {
    const char quote = text[i];
    if (quote == '\'') {
        return std::min(text.find('\'', i + 1), text.size());
    }
    for (++i; i < text.size() && text[i] != quote; ++i) {
        if (text[i] == '\\') {
            ++i;
        } else if (substitution_at(text, i)) {
            i = substitution_end(text, i, depth + 1).value_or(text.size());
        }
    }
    return std::min(i, text.size());
}

// Does the word `keyword` stand at text[i], where a command starts?
bool keyword_at(std::string_view text, std::size_t i, std::string_view keyword) {
    const auto rest = text.substr(i);
    if (!rest.starts_with(keyword) ||
        (rest.size() > keyword.size() &&
         !std::string_view(" \t\n;&|)").contains(rest[keyword.size()]))) {
        return false;
    }
    const auto before = text.substr(0, text.substr(0, i).find_last_not_of(" \t") + 1);
    if (before.empty() || std::string_view("(){;&|\n`").contains(before.back())) {
        return true;
    }
    return before.size() < i &&
           (before.ends_with(" then") || before.ends_with(" do") || before.ends_with(" else") ||
            before.ends_with("\nthen") || before.ends_with("\ndo") || before.ends_with("\nelse"));
}

// Where the substitution_at text[i] ends, on its last character. nullopt: it has no end, which is a
// syntax error (the shell runs nothing then), or is nested deeper than any line a person reads.
std::optional<std::size_t> substitution_end(std::string_view text, std::size_t i, int depth) {
    constexpr int kDeepest = 32;
    if (text[i] == '`') {
        for (++i; i < text.size() && text[i] != '`'; ++i) {
            i += text[i] == '\\' ? 1U : 0U;
        }
        return i < text.size() ? std::optional(i) : std::nullopt;
    }
    if (const auto end = arithmetic_end(text, i); end || depth > kDeepest) {
        return end;
    }
    int open = 0;
    std::vector<int> cases; // the brackets open around each `case`: `main)` in it closes none
    std::vector<Heredoc> pending;
    for (++i; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\\') {
            ++i;
        } else if (text.substr(i).starts_with("$'")) {
            i = ansi_end(text, i);
        } else if (c == '\'' || c == '"') {
            i = quote_end(text, i, depth);
        } else if (c == '#' && std::string_view(" \t\n;(").contains(text[i - 1])) {
            i = std::min(text.find('\n', i), text.size()) - 1;
        } else if (const auto sum = arithmetic_end(text, i)) {
            i = *sum;
        } else if (text.substr(i).starts_with("<<<")) {
            i += 2; // a here-string, whose second `<` would start a here-document
        } else if (auto h = heredoc_at(text, i)) {
            pending.push_back(std::move(*h));
        } else if (keyword_at(text, i, "case")) {
            cases.push_back(open);
        } else if (!cases.empty() && keyword_at(text, i, "esac")) {
            cases.pop_back();
        } else if (c == '\n') {
            for (const auto& opened : std::exchange(pending, {})) {
                i = heredoc_end(text, i + 1, opened).past - 1;
            }
        } else if (c == '(') {
            ++open;
        } else if (c == ')' && (cases.empty() || cases.back() != open)) {
            --open;
            if (open == 0) {
                return i;
            }
        }
    }
    return std::nullopt;
}

// Finds the substitutions of one text. Behind one without an end it looks for no other: each would
// be read to the end of the text again.
class Substitutions {
public:
    explicit Substitutions(std::string_view text) : text_(text) {}

    std::optional<std::size_t> end(std::size_t i) {
        if (unclosed_ || !substitution_at(text_, i)) {
            return std::nullopt;
        }
        const auto at = substitution_end(text_, i);
        unclosed_ = !at;
        return at;
    }

    [[nodiscard]] bool unclosed() const { return unclosed_; }

private:
    std::string_view text_;
    bool unclosed_ = false;
};

// The line that a substitution from text[from] to text[to] runs; empty for arithmetic.
std::string substituted(std::string_view text, std::size_t from, std::size_t to) {
    if (text[from] == '$') {
        return arithmetic_end(text, from) ? std::string()
                                          : std::string(text.substr(from + 2, to - from - 2));
    }
    std::string line;
    for (auto k = from + 1; k < to; ++k) {
        k += text[k] == '\\' && std::string_view("$`\\\"").contains(text[k + 1]) ? 1U : 0U;
        line += text[k];
    }
    return line;
}

// The text of `$(cat <<'EOF' … EOF)` at text[i], the usual way to give an argument of many lines:
// the shell expands nothing in it, so it is as literal as single quotes. Then `i` is at the `)`.
// nullopt for any other substitution, or a bare delimiter with something to expand.
std::optional<std::string> literal_substitution(std::string_view text, std::size_t& i) {
    constexpr std::string_view kBlank = " \t\n";
    constexpr std::string_view kCat = "cat";
    const auto skip = [text](std::size_t from, std::string_view blanks) {
        return std::min(text.find_first_not_of(blanks, from), text.size());
    };
    if (!text.substr(i).starts_with("$(")) {
        return std::nullopt;
    }
    auto at = skip(i + 2, kBlank);
    if (!text.substr(at).starts_with(kCat)) {
        return std::nullopt;
    }
    at = skip(at + kCat.size(), " \t");
    const auto h = heredoc_at(text, at);
    if (!h) {
        return std::nullopt;
    }
    const auto line_end = skip(at + 1, " \t");
    if (line_end == text.size() || text[line_end] != '\n') {
        return std::nullopt; // `<<'EOF' | sed …`: another command has its hands in it
    }
    const auto from = line_end + 1;
    const auto past = heredoc_end(text, from, *h).past;
    const auto close = skip(past, kBlank);
    if (close == text.size() || text[close] != ')') {
        return std::nullopt;
    }
    auto body = text.substr(from, past - from);
    body = body.substr(0, body.rfind(h->delimiter)); // the closing line, and the tabs before it
    body = body.substr(0, body.find_last_not_of("\t\n") + 1);
    if (!h->literal && body.find_first_of("$`\\") != std::string_view::npos) {
        return std::nullopt;
    }
    i = close;
    return std::string(body);
}

} // namespace

Parsed parse_commands(std::string_view text) {
    Parsed out;
    bool ticked = false; // between two backticks
    Words words;
    std::string word;
    bool in_word = false;
    std::vector<bool> flags; // one per word
    bool expanding = false;  // the current word
    bool cut = false;        // Parsed::cut of the command that is being read
    bool quoted = false;     // the current word has a quote or a backslash: never a fd number
    std::string inside;      // Parsed::inside of the command that is being read
    std::string brackets;    // Parsed::brackets of it
    std::vector<Redir> redirs;
    std::optional<Redir> to; // an operator waiting for its word
    auto end_word = [&] {
        if (!in_word) {
            return;
        }
        if (to) {
            to->target = std::exchange(word, {});
            to->expands = std::exchange(expanding, false);
            redirs.push_back(std::move(*to));
            to.reset();
        } else {
            words.push_back(std::exchange(word, {}));
            flags.push_back(std::exchange(expanding, false));
        }
        in_word = false;
        quoted = false;
    };
    auto end_command = [&](Link link) {
        end_word();
        to.reset(); // `echo >;`: no word, no redirection
        if (!words.empty() || !redirs.empty()) {
            out.commands.push_back(std::exchange(words, {}));
            out.expands.push_back(std::exchange(flags, {}));
            out.cut.push_back(std::exchange(cut, false));
            out.redirects.push_back(std::exchange(redirs, {}));
            out.inside.push_back(std::exchange(inside, {}));
            out.brackets.push_back(std::exchange(brackets, {}));
            out.links.push_back(link);
        }
    };
    // A bare `$(…)` ends the command here: its output lands in the word before it.
    auto splice = [&](char bracket = '(') {
        out.nested = true;
        end_word();
        if (bracket == '(' && !flags.empty()) {
            flags.back() = true;
            cut = true;
        }
        end_command(Link::next);
        brackets += bracket;
    };
    // The word before an operator is its fd when it is a bare number (`2>`).
    auto take_fd = [&] {
        int fd = -1;
        if (in_word && !quoted && !expanding && !word.empty() && word.size() < 4 &&
            std::ranges::all_of(word, [](char c) { return c >= '0' && c <= '9'; })) {
            fd = std::stoi(word);
            word.clear();
            in_word = false;
        }
        return fd;
    };
    auto redirect = [&](std::string op, std::size_t& i) { // at text[i]
        const int fd = take_fd();
        end_word();
        i += op.size() - 1;
        to = Redir{.fd = op.starts_with('&') ? -2 : fd, .op = std::move(op), .target = {}};
    };
    char quote = 0;
    Substitutions substitutions(text);
    std::vector<Heredoc> pending; // opened on this line, their bodies start after the newline
    std::size_t line_from = 0;    // the first command of this line
    std::size_t sum = 0;          // where the last `((…))` ends: its `<<` opens no here-document
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '#' && quote == 0 && !in_word) { // to the end of the line, or of its backticks
            i = std::min(text.find_first_of(ticked ? "\n`" : "\n", i), text.size()) - 1;
            continue;
        }
        const auto at = [&](std::string_view s) { return text.substr(i, s.size()) == s; };
        // The two-character operator at text[i], else the one-character one.
        const auto longest = [&](std::initializer_list<std::string_view> two,
                                 std::string_view one) {
            const auto* hit = std::ranges::find_if(two, at);
            return std::string(hit == two.end() ? one : *hit);
        };
        if (quote == '\'') {
            if (c == '\'') {
                quote = 0;
            } else {
                word.push_back(c);
            }
            continue;
        }
        if (quote == '"') {
            if (c == '"') {
                quote = 0;
            } else if (c == '\\' && i + 1 < text.size()) {
                word.push_back(text[++i]);
            } else if (const auto said = substitutions.unclosed() ? std::nullopt
                                                                  : literal_substitution(text, i)) {
                word += *said;
            } else if (const auto end = substitutions.end(i)) {
                expanding = true;
                word += text.substr(i, *end + 1 - i);
                inside += substituted(text, i, *end) + "\n";
                i = *end;
            } else {
                expanding = expanding || expansion_at(text, i);
                word.push_back(c);
            }
            continue;
        }
        switch (c) {
        case '\'':
        case '"':
            quote = c;
            in_word = true;
            quoted = true;
            break;
        case '\\':
            if (i + 1 < text.size()) {
                const char next = text[++i];
                if (next != '\n') {
                    word.push_back(next);
                    in_word = true;
                    quoted = true;
                }
            }
            break;
        case ' ':
        case '\t':
            end_word();
            break;
        case '$':
            if (at("$'")) {
                i = ansi_end(text, i, &word);
                in_word = true;
                quoted = true;
            } else if (at("$\"")) {
                break; // a text to translate: as it is without the `$`
            } else if (const auto end = arithmetic_end(text, i)) {
                expanding = true;
                word += text.substr(i, *end + 1 - i);
                in_word = true;
                i = *end;
            } else if (i + 1 < text.size() && text[i + 1] == '(') {
                ++i;
                splice();
            } else {
                expanding = expanding || expansion_at(text, i);
                word.push_back(c);
                in_word = true;
            }
            break;
        case '<':
            if (at("<(")) {
                ++i; // a process substitution: a command of its own
                splice();
            } else if (at("<<<")) {
                redirect("<<<", i); // a here-string: its word is data on this line
            } else if (auto h = i < sum ? std::nullopt : heredoc_at(text, i)) {
                const int fd = take_fd();
                end_word();
                redirs.push_back(Redir{.fd = fd,
                                       .op = h->strip_tabs ? "<<-" : "<<",
                                       .target = h->delimiter,
                                       .expands = false,
                                       .body = {},
                                       .literal = h->literal});
                pending.push_back(std::move(*h));
            } else {
                redirect(longest({"<&", "<>"}, "<"), i);
            }
            break;
        case '>':
            if (at(">(")) {
                ++i;
                splice();
            } else {
                redirect(longest({">>", ">|", ">&"}, ">"), i);
            }
            break;
        case '\n': {
            end_command(Link::next);
            for (const auto& h : pending) {
                const auto from = i + 1;
                const auto end = heredoc_end(text, from, h);
                i = end.past - 1;
                const auto body = text.substr(std::min(from, text.size()), i + 1 - from);
                out.heredocs += body;
                out.open = !end.found;
                bool expands = false;
                std::string runs;
                Substitutions in_body(body);
                for (std::size_t b = 0; !h.literal && b < body.size(); ++b) {
                    if (body[b] == '\\') {
                        ++b;
                        continue;
                    }
                    expands = expands || expansion_at(body, b);
                    if (const auto last = in_body.end(b)) {
                        runs += substituted(body, b, *last) + "\n";
                        b = *last;
                    }
                }
                // The first here-document of that delimiter still without a body is this one.
                const auto its = [&h](const Redir& r) {
                    return (r.op == "<<" || r.op == "<<-") && r.body.empty() &&
                           r.target == h.delimiter;
                };
                for (std::size_t k = line_from; k < out.redirects.size(); ++k) {
                    const auto r = std::ranges::find_if(out.redirects[k], its);
                    if (r != out.redirects[k].end()) {
                        r->body = std::string(body);
                        r->expands = expands;
                        out.inside[k] += runs;
                        break;
                    }
                }
            }
            pending.clear();
            line_from = out.commands.size();
            break;
        }
        case '`':
            ticked = !ticked;
            splice(ticked ? '(' : ')');
            break;
        case '&':
            if (at("&>>") || at("&>")) {
                redirect(at("&>>") ? "&>>" : "&>", i);
            } else if (at("&&")) {
                ++i;
                end_command(Link::and_then);
            } else {
                end_command(Link::background);
            }
            break;
        case '|':
            if (at("||")) {
                ++i;
                end_command(Link::or_else);
            } else {
                i += at("|&") ? 1UZ : 0UZ;
                end_command(Link::pipe);
            }
            break;
        case '(':
        case ')':
            sum = std::max(sum, arithmetic_end(text, i).value_or(0));
            // `rm !(keep)`: with `extglob` the shell finds what that names.
            cut = cut || (c == '(' && !words.empty() && !word.empty() &&
                          std::string_view("!?*+@").contains(word.back()));
            out.nested = true;
            end_command(Link::next);
            brackets += c;
            break;
        case ';':
            end_command(Link::next);
            break;
        default:
            word.push_back(c);
            in_word = true;
            break;
        }
    }
    end_command(Link::next);
    out.open = out.open || !pending.empty();
    return out;
}

bool ends_in_heredoc(std::string_view command) {
    return parse_commands(command).open;
}

std::vector<Words> simple_commands(std::string_view text) {
    return parse_commands(text).commands;
}

std::string_view basename(std::string_view w) {
    const auto slash = w.rfind('/');
    return slash == std::string_view::npos ? w : w.substr(slash + 1);
}

bool is_assignment(std::string_view w) {
    const auto eq = w.find('=');
    if (eq == std::string_view::npos || eq == 0) {
        return false;
    }
    return std::ranges::all_of(w.substr(0, eq), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
    });
}

bool is_appending(std::string_view w) {
    const auto plus = w.find("+=");
    return plus != std::string_view::npos && is_assignment(std::string(w.substr(0, plus)) + "=");
}

namespace {

std::size_t past_keywords(const Words& w, std::size_t i) {
    static constexpr std::array<std::string_view, 10> kKeywords{
        "if", "while", "until", "do", "then", "else", "elif", "{", "!", "coproc"};
    while (i < w.size() && (is_assignment(w[i]) || is_appending(w[i]) || w[i] == "function" ||
                            std::ranges::contains(kKeywords, w[i]))) {
        i += w[i] == "function" ? 2U : 1U; // `function f { rm x; }`
    }
    return std::min(i, w.size());
}

} // namespace

std::size_t program_index(const Words& w) {
    auto i = past_keywords(w, 0);
    if (i < w.size() && w[i] == "time") { // a keyword as well, with `-p` alone
        i = past_keywords(w, i + (i + 1 < w.size() && w[i + 1] == "-p" ? 2 : 1));
    }
    return i;
}

std::size_t command_index(const Words& w) {
    struct Wrapper {
        std::string_view name;
        std::string_view with_value; // the letters of options with one
        std::size_t operands = 0;
    };

    static constexpr std::array<Wrapper, 15> kWrappers{{{"sudo", "ughpCrtTDRU"},
                                                        {"doas", "uC"},
                                                        {"env", "uC"},
                                                        {"nice", "n"},
                                                        {"ionice", "cnpPu"},
                                                        {"timeout", "ks", 1},
                                                        {"flock", "wE", 1},
                                                        {"stdbuf", "ioe"},
                                                        {"setsid", ""},
                                                        {"nohup", ""},
                                                        {"time", "fo"},
                                                        {"command", ""},
                                                        {"builtin", ""},
                                                        {"exec", "a"},
                                                        {"busybox", ""}}};
    static constexpr std::array<std::string_view, 6> kLongWithValue{
        "--signal", "--kill-after", "--user", "--group", "--chdir", "--adjustment"};
    auto i = past_keywords(w, 0);
    while (i < w.size()) {
        const auto* const wrapper = std::ranges::find(kWrappers, basename(w[i]), &Wrapper::name);
        if (wrapper == kWrappers.end() ||
            (wrapper->name == "command" && i + 1 < w.size() &&
             (w[i + 1] == "-v" || w[i + 1] == "-V"))) { // asks for a program and runs none
            break;
        }
        for (++i; i < w.size() && w[i].size() > 1 && w[i].starts_with('-');) {
            const std::string_view a = w[i++];
            if (a == "--") {
                break;
            }
            i += (a.size() == 2 && wrapper->with_value.contains(a[1])) ||
                         std::ranges::contains(kLongWithValue, a)
                     ? 1U
                     : 0U;
        }
        i = past_keywords(w, i + wrapper->operands);
    }
    return std::min(i, w.size());
}

namespace {

bool is_cat(const Words& w) { // with no file of its own
    const auto i = command_index(w);
    return i + 1 == w.size() && basename(w[i]) == "cat";
}

} // namespace

const Redir* here_document(const Parsed& parsed, std::size_t at) {
    for (const auto& r : parsed.redirects[at] | std::views::reverse) {
        if (r.op.starts_with('<') && r.fd <= 0) { // the last one counts
            return r.op == "<<" || r.op == "<<-" ? &r : nullptr;
        }
    }
    return at > 0 && parsed.pipes(at - 1) && is_cat(parsed.commands[at - 1])
               ? here_document(parsed, at - 1)
               : nullptr;
}

std::string inner_line(const Parsed& parsed, std::size_t at, std::size_t k) {
    static constexpr std::array<std::string_view, 5> kShells{"bash", "sh", "zsh", "dash", "ksh"};
    const auto& w = parsed.commands[at];
    std::string line;
    if (w[k] == "eval") {
        for (const auto& word : std::span(w).subspan(k + 1)) {
            line += word + " ";
        }
        return line;
    }
    if (!std::ranges::contains(kShells, basename(w[k]))) {
        return line;
    }
    bool given = false; // `-c`: the first word that is no option is the line
    for (++k; k < w.size() && (w[k].starts_with('-') || w[k].starts_with('+')); ++k) {
        const std::string_view option = w[k];
        if (option.starts_with("--")) {
            k += option == "--rcfile" || option == "--init-file" ? 1U : 0U;
            continue;
        }
        given = given || (option.starts_with('-') && option.contains('c'));
        // `-euo pipefail`, `-O extglob`: each takes a word of its own.
        k += static_cast<std::size_t>(
            std::ranges::count_if(option, [](char c) { return c == 'o' || c == 'O'; }));
    }
    if (given) {
        return k < w.size() ? w[k] : line;
    }
    const auto* const here = k == w.size() ? here_document(parsed, at) : nullptr;
    return here == nullptr ? line : here->body;
}

namespace {

// `\n` and `\t` as what they stand for; nullopt for any other backslash.
std::optional<std::string> unescaped(std::string_view text) {
    std::string said;
    for (std::size_t at = 0; at < text.size(); ++at) {
        const auto two = text.substr(at, 2);
        if (two == "\\n" || two == "\\t") {
            said += two == "\\n" ? '\n' : '\t';
            ++at;
        } else if (text[at] == '\\') {
            return std::nullopt;
        } else {
            said += text[at];
        }
    }
    return said;
}

// What `printf` prints with this format; nullopt for all but `%s`, `\n` and `\t`, and for more than
// a public text can hold.
std::optional<std::string> formatted(std::string_view format, std::span<const std::string> words) {
    constexpr std::size_t kMost = 1UZ << 20U;
    std::vector<std::string> between; // what stands around each `%s`
    for (auto rest = format;;) {
        const auto at = rest.find('%');
        const auto piece = unescaped(rest.substr(0, at));
        if (!piece || (at != rest.npos && rest.substr(at, 2) != "%s")) {
            return std::nullopt;
        }
        between.push_back(*piece);
        if (at == rest.npos) {
            break;
        }
        rest.remove_prefix(at + 2);
    }
    std::string said;
    do { // the format again while words are left
        for (std::size_t k = 0; k < between.size(); ++k) {
            said += between[k];
            if (k + 1 < between.size() && !words.empty()) {
                said += words.front();
                words = words.subspan(1);
            }
            if (said.size() > kMost) {
                return std::nullopt;
            }
        }
    } while (!words.empty() && between.size() > 1);
    return said;
}

// What command `k` prints when the line itself says it: a here-document through `cat`, or `echo`
// and `printf`.
std::optional<std::string> printed(const Parsed& parsed, std::size_t k) {
    const auto& w = parsed.commands[k];
    const auto i = command_index(w);
    if (i >= w.size() || w[i] == ":") {
        return std::string(); // `> notes.md`
    }
    if ((w[i] == "echo" || w[i] == "printf") && !std::ranges::contains(parsed.expands[k], true)) {
        const auto words = std::span(w).subspan(i + 1);
        if (w[i] == "echo") { // which shell takes escapes without `-e` is not asked
            std::string said;
            for (const auto& word : words) {
                said += word + " ";
            }
            return unescaped(said);
        }
        return words.empty() || words[0].starts_with('-') ? std::nullopt
                                                          : formatted(words[0], words.subspan(1));
    }
    const auto* const here = is_cat(w) ? here_document(parsed, k) : nullptr;
    return here == nullptr || here->expands ? std::nullopt : std::optional(here->body);
}

// Has command `k` run whenever `at` does? Not behind a condition, and what stands before `&&` is
// one: a `cd` or a `mkdir` can fail, too.
bool runs_before(const Parsed& parsed, std::size_t k, std::size_t at) {
    if (parsed.links[k] == Link::background ||
        std::ranges::any_of(std::span(parsed.commands).first(k + 1), opens_block)) {
        return false;
    }
    bool conditional = false;
    for (auto j = k;
         j > 0 && parsed.links[j - 1] != Link::next && parsed.links[j - 1] != Link::background;
         --j) {
        if (parsed.links[j - 1] == Link::or_else) {
            return false;
        }
        conditional = conditional || parsed.links[j - 1] == Link::and_then;
    }
    return !conditional ||
           std::all_of(parsed.links.begin() + static_cast<std::ptrdiff_t>(k),
                       parsed.links.begin() + static_cast<std::ptrdiff_t>(at),
                       [](Link l) { return l == Link::and_then || l == Link::pipe; });
}

} // namespace

Written written_before(const Parsed& parsed, std::size_t at, std::string_view file) {
    const auto wanted = std::filesystem::path(file).lexically_normal();
    std::size_t last_move = 0; // past the last command before `at` that changes the directory
    for (std::size_t k = 0; k < at; ++k) {
        const auto& w = parsed.commands[k];
        const auto i = command_index(w);
        if (i < w.size() && (w[i] == "cd" || w[i] == "pushd" || w[i] == "popd")) {
            last_move = k + 1;
        }
    }
    Written out;
    for (std::size_t k = 0; k < at; ++k) {
        // By then the same name may be another file: past a `cd`, or out of a subshell with one.
        const bool moved = last_move > (parsed.nested ? 0 : k);
        for (const auto& r : parsed.redirects[k]) {
            if (!r.op.contains('>')) {
                continue;
            }
            const auto target = std::filesystem::path(r.target).lexically_normal();
            const bool same = target == wanted && (!moved || wanted.is_absolute());
            if (!same && ((!moved && target.is_absolute() == wanted.is_absolute()) ||
                          target.filename() != wanted.filename())) {
                continue;
            }
            if (same && !r.op.contains(">>") && runs_before(parsed, k, at)) {
                out = {.sure = true};
            }
            const auto text = r.fd == -1 || r.fd == 1 ? printed(parsed, k) : std::nullopt;
            out.text += text.value_or("");
            out.unseen = out.unseen || !text;
        }
    }
    return out;
}

std::filesystem::path home_path(std::string_view word) {
    if (word != "~" && !word.starts_with("~/")) {
        return word;
    }
    const char* const home = std::getenv("HOME"); // NOLINT(concurrency-mt-unsafe): never set here
    return std::filesystem::path(home == nullptr ? "" : home) /
           word.substr(std::min<std::size_t>(word.size(), 2));
}

std::optional<std::filesystem::path> named_dir(std::string_view word,
                                               const std::filesystem::path& from) {
    if (word.empty() || word.find_first_of("$*?[`") != std::string_view::npos) {
        return std::nullopt;
    }
    auto path = home_path(word);
    std::error_code ec;
    if (word.starts_with('~') && (path == word || std::filesystem::exists(from / word, ec))) {
        return std::nullopt;
    }
    return path;
}

Block block_word(std::string_view word) {
    static constexpr std::array<std::string_view, 7> kOpen{
        "if", "while", "until", "for", "case", "select", "{"};
    static constexpr std::array<std::string_view, 4> kClose{"fi", "done", "esac", "}"};
    return std::ranges::contains(kOpen, word)    ? Block::opens
           : word == "else" || word == "elif"    ? Block::parts
           : std::ranges::contains(kClose, word) ? Block::closes
                                                 : Block::none;
}

bool opens_block(const Words& w) {
    static constexpr std::array<std::string_view, 16> kKeywords{"for",
                                                                "while",
                                                                "until",
                                                                "if",
                                                                "then",
                                                                "else",
                                                                "elif",
                                                                "fi",
                                                                "case",
                                                                "esac",
                                                                "do",
                                                                "done",
                                                                "{",
                                                                "}",
                                                                "select",
                                                                "function"};
    return !w.empty() && std::ranges::contains(kKeywords, std::string_view(w[0]));
}

std::string shell_word(std::string_view w) {
    const bool safe = !w.empty() && std::ranges::all_of(w, [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 ||
               std::string_view("_./:=@%+,-").contains(c);
    });
    if (safe) {
        return std::string(w);
    }
    std::string out = "'";
    for (const char c : w) {
        out += c == '\'' ? std::string("'\\''") : std::string(1, c);
    }
    return out + "'";
}

bool cd_may_not_last(const Parsed& parsed, std::size_t at) {
    for (std::size_t k = at; k < parsed.links.size() && parsed.links[k] != Link::next; ++k) {
        if (parsed.links[k] == Link::background || (k == at && parsed.pipes(k))) {
            return true;
        }
    }
    for (; at > 0; --at) {
        const auto link = parsed.links[at - 1];
        if (link == Link::next || link == Link::background) {
            return false;
        }
        const auto& before = parsed.commands[at - 1];
        if (link != Link::and_then || before.empty() || before.front() != "cd") {
            return true;
        }
    }
    return false;
}

bool cd_may_be_left_out(const Parsed& parsed, std::size_t at) {
    return at > 0 && (parsed.links[at - 1] == Link::or_else || parsed.pipes(at - 1));
}

std::optional<std::string> cd_target(const Words& w) {
    if (w.empty() || (w.front() != "cd" && w.front() != "pushd")) {
        return std::nullopt;
    }
    std::size_t k = 1;
    while (k < w.size() && w[k].size() > 1 && w[k].starts_with('-')) {
        if (w[k++] == "--") {
            break;
        }
    }
    if (k == w.size()) {
        return "~";
    }
    return k + 1 == w.size() ? std::optional(w[k]) : std::nullopt;
}

std::filesystem::path
cd_path(const Words& w, const std::filesystem::path& from, const std::filesystem::path& to) {
    bool physical = false; // the last of -L and -P counts
    for (std::size_t k = 1; k < w.size() && w[k].starts_with('-') && w[k] != "--"; ++k) {
        const auto last = w[k].find_last_of("LP");
        physical = last == std::string::npos ? physical : w[k][last] == 'P';
    }
    std::error_code ec;
    const auto dir = physical ? std::filesystem::weakly_canonical(from / to, ec)
                              : (from / to).lexically_normal();
    // `a/..` leaves a slash at the end: the same place by another name.
    return dir.has_filename() || !dir.has_relative_path() ? dir : dir.parent_path();
}

std::optional<std::filesystem::path> cd_to(const Words& w, const std::filesystem::path& from) {
    const auto word = cd_target(w);
    const auto to = word && !word->starts_with('-') ? named_dir(*word, from) : std::nullopt;
    return to ? std::optional(cd_path(w, from, *to)) : std::nullopt;
}

bool literal_cd(const Words& w) {
    if (w.size() != 2 || w[0] != "cd") {
        return false;
    }
    const std::string_view d = w[1];
    return !d.empty() && !d.starts_with('-') && !d.starts_with('~') &&
           d.find_first_of("$*?[`") == std::string_view::npos;
}

std::vector<std::vector<std::string>> command_words(std::string_view command) {
    auto commands = simple_commands(command);
    for (auto& w : commands) {
        w.erase(w.begin(), w.begin() + static_cast<std::ptrdiff_t>(command_index(w)));
    }
    std::erase_if(commands, [](const Words& w) { return w.empty(); });
    return commands;
}

} // namespace lol::guards
