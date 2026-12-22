#include "lol/guards/shell.hpp"

#include "lol/guards/guards.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::guards {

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

// Index just past the body of `h` that starts at text[from] (a line equal to the delimiter ends
// it; an unterminated body runs to the end, as in the shell).
std::size_t skip_heredoc_body(std::string_view text, std::size_t from, const Heredoc& h) {
    while (from < text.size()) {
        const auto nl = text.find('\n', from);
        auto line = text.substr(from, nl == std::string_view::npos ? text.npos : nl - from);
        if (h.strip_tabs) {
            while (line.starts_with('\t')) {
                line.remove_prefix(1);
            }
        }
        from = nl == std::string_view::npos ? text.size() : nl + 1;
        if (line == h.delimiter) {
            break;
        }
    }
    return from;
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
    const auto past = skip_heredoc_body(text, from, *h);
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
    std::size_t here = 0;                         // where the character being read is
    std::size_t started = std::string_view::npos; // where the command being read starts
    Words words;
    std::string word;
    bool in_word = false;
    std::vector<bool> flags; // one per word
    bool expanding = false;  // the current word
    bool quoted = false;     // the current word has a quote or a backslash: never a fd number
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
            out.redirects.push_back(std::exchange(redirs, {}));
            out.links.push_back(link);
            const auto source = text.substr(started, here - started);
            out.sources.push_back(source.substr(0, source.find_last_not_of(" \t\n") + 1));
        }
        started = std::string_view::npos;
    };
    // A bare `$(…)` ends the command here: its output lands in the word before it.
    auto splice = [&] {
        out.nested = true;
        end_word();
        if (!flags.empty()) {
            flags.back() = true;
        }
        end_command(Link::next);
    };
    // An operator at text[i]: the word before it is its fd when it is a bare number (`2>`).
    auto redirect = [&](std::string op, std::size_t& i) {
        int fd = -1;
        if (in_word && !quoted && !expanding && !word.empty() && word.size() < 4 &&
            std::ranges::all_of(word, [](char c) { return c >= '0' && c <= '9'; })) {
            fd = std::stoi(word);
            word.clear();
            in_word = false;
        }
        end_word();
        i += op.size() - 1;
        to = Redir{.fd = op.starts_with('&') ? -2 : fd, .op = std::move(op), .target = {}};
    };
    char quote = 0;
    std::vector<Heredoc> pending; // opened on this line, their bodies start after the newline
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        here = i;
        if (started == std::string_view::npos && !std::string_view(" \t\n;&|()").contains(c)) {
            started = i;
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
            } else if (const auto said = literal_substitution(text, i)) {
                word += *said;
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
            if (i + 1 < text.size() && text[i + 1] == '(') {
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
            } else if (auto h = heredoc_at(text, i)) {
                end_word();
                redirs.push_back(Redir{.fd = -1,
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
                i = skip_heredoc_body(text, from, h) - 1;
                const auto body = text.substr(std::min(from, text.size()), i + 1 - from);
                out.heredocs += body;
                bool expands = false;
                for (std::size_t b = 0; !h.literal && b < body.size(); ++b) {
                    if (body[b] == '\\') {
                        ++b;
                    } else if (expansion_at(body, b)) {
                        expands = true;
                    }
                }
                // The first here-document of that delimiter still without a body is this one.
                for (auto& r : out.redirects | std::views::join) {
                    if ((r.op == "<<" || r.op == "<<-") && r.body.empty() &&
                        r.target == h.delimiter) {
                        r.body = std::string(body);
                        r.expands = expands;
                        break;
                    }
                }
            }
            pending.clear();
            break;
        }
        case '`':
            splice();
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
            out.nested = true;
            end_command(Link::next);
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
    here = text.size();
    end_command(Link::next);
    return out;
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

std::size_t command_index(const Words& w) {
    static constexpr std::array<std::string_view, 12> kSkip{
        "do", "then", "else", "elif", "{", "!", "time", "sudo", "exec", "command", "nohup", "env"};
    std::size_t i = 0;
    while (i < w.size() && (std::ranges::find(kSkip, w[i]) != kSkip.end() || is_assignment(w[i]))) {
        ++i;
    }
    return i;
}

namespace {

bool is_cat(const Words& w) { // with no file of its own
    const auto i = command_index(w);
    return i + 1 == w.size() && basename(w[i]) == "cat";
}

} // namespace

const Redir* here_document(const Parsed& parsed, std::size_t at) {
    for (const auto& r : parsed.redirects[at] | std::views::reverse) {
        if (r.op.starts_with('<')) { // the last one counts
            return r.op == "<<" || r.op == "<<-" ? &r : nullptr;
        }
    }
    return at > 0 && parsed.pipes(at - 1) && is_cat(parsed.commands[at - 1])
               ? here_document(parsed, at - 1)
               : nullptr;
}

Written written_before(const Parsed& parsed, std::size_t at, std::string_view file) {
    const auto normal = [](std::string_view p) {
        return std::filesystem::path(p).lexically_normal();
    };
    Written out;
    for (std::size_t k = 0; k < at; ++k) {
        for (const auto& r : parsed.redirects[k]) {
            if (!r.op.contains('>') || r.op == ">&" || normal(r.target) != normal(file)) {
                continue;
            }
            const auto* const said =
                is_cat(parsed.commands[k]) ? here_document(parsed, k) : nullptr;
            out.here = true;
            out.text = r.op.contains(">>") || said == nullptr || said->expands
                           ? std::nullopt
                           : std::optional(said->body);
        }
    }
    return out;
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
