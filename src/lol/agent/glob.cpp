#include "lol/agent/glob.hpp"

#include <bitset>
#include <string>
#include <utility>
#include <vector>

namespace lol::agent {

namespace {

// The `{…}` group opening at `open`: its closing index and the top-level `,` positions; npos
// for the close when unbalanced (the brace is then a literal character).
struct BraceGroup {
    std::size_t close = std::string_view::npos;
    std::vector<std::size_t> commas;
};

BraceGroup brace_group(std::string_view pattern, std::size_t open) {
    BraceGroup g;
    int depth = 0;
    for (auto i = open; i < pattern.size(); ++i) {
        if (pattern[i] == '{') {
            ++depth;
        } else if (pattern[i] == '}' && --depth == 0) {
            g.close = i;
            return g;
        } else if (pattern[i] == ',' && depth == 1) {
            g.commas.push_back(i);
        }
    }
    g.commas.clear();
    return g;
}

bool class_match(std::string_view pattern, std::size_t& p, char c) {
    // pattern[p] == '['; on return p is past the `]`.
    auto i = p + 1;
    const bool negate = i < pattern.size() && (pattern[i] == '!' || pattern[i] == '^');
    if (negate) {
        ++i;
    }
    bool hit = false;
    const auto first = i;
    while (i < pattern.size() && (pattern[i] != ']' || i == first)) {
        if (i + 2 < pattern.size() && pattern[i + 1] == '-' && pattern[i + 2] != ']') {
            hit = hit || (c >= pattern[i] && c <= pattern[i + 2]);
            i += 3;
        } else {
            hit = hit || c == pattern[i];
            ++i;
        }
    }
    p = i + 1;
    return hit != negate;
}

// Recursive matcher over (pattern pos, path pos, literal) states, each settled at most once: a
// state that failed is remembered, so stacked `**` and `*` never backtrack exponentially. A
// `{a,b}` group is tried one alternative at a time, joined to the rest of the pattern only when
// reached: a matcher over that text, which hands back to this one what lies behind the
// alternative. So the rest of a pattern is settled once for all of them, and groups never multiply.
// `literal`: no wildcard so far; such a pattern also owns everything below the dir it names
// (`src/net` and `src/net/` match `src/net/a.cpp`, like `src/net/**`).
class Matcher {
public:
    Matcher(std::string_view pat, std::string_view str)
        : Matcher(pat, str, nullptr, pat.size(), 0) {}

    bool run(std::size_t p, std::size_t s, bool literal) {
        if (is_outers(p)) {
            return outer_->run(rest_ + (p - joined_), s, literal);
        }
        const auto key = ((p * (str_.size() + 1)) + s) * 2 + (literal ? 1 : 0);
        if (failed_[key]) {
            return false;
        }
        const bool hit = step(p, s, literal);
        if (!hit) {
            failed_[key] = true;
        }
        return hit;
    }

private:
    // `pat` from `joined` on is the text of `outer` from `rest` on, which settles it.
    Matcher(std::string_view pat,
            std::string_view str,
            Matcher* outer,
            std::size_t joined,
            std::size_t rest)
        : pat_(pat)
        , str_(str)
        , outer_(outer)
        , joined_(joined)
        , rest_(rest)
        , failed_((joined + 1) * (str.size() + 1) * 2, false) {}

    [[nodiscard]] bool is_outers(std::size_t p) const {
        return outer_ != nullptr && p >= joined_ && joined_ < pat_.size();
    }

    bool step(std::size_t p, std::size_t s, bool literal) {
        const auto pat = pat_;
        const auto str = str_;
        while (p < pat.size()) {
            if (is_outers(p)) {
                return run(p, s, literal);
            }
            if (pat[p] == '{') {
                auto g = brace_group(pat, p);
                if (g.close != std::string_view::npos) {
                    const auto rest = g.close + 1;
                    auto begin = p + 1;
                    g.commas.push_back(g.close);
                    for (auto end : g.commas) {
                        std::string next(pat.substr(begin, end - begin));
                        const auto joined = next.size();
                        next += pat.substr(rest);
                        if (Matcher(next, str, this, joined, rest).run(0, s, literal)) {
                            return true;
                        }
                        begin = end + 1;
                    }
                    return false;
                }
            }
            if (pat.substr(p, 2) == "**") {
                auto q = p + 2;
                const bool dir_form = q < pat.size() && pat[q] == '/';
                if (dir_form) {
                    ++q; // `**/` matches zero or more whole directories
                }
                for (auto k = s; k <= str.size(); ++k) {
                    const bool boundary = !dir_form || k == s || str[k - 1] == '/';
                    if (boundary && run(q, k, false)) {
                        return true;
                    }
                }
                return false;
            }
            if (pat[p] == '*') {
                for (auto k = s; k <= str.size(); ++k) {
                    if (run(p + 1, k, false)) {
                        return true;
                    }
                    if (k < str.size() && str[k] == '/') {
                        break;
                    }
                }
                return false;
            }
            if (s >= str.size()) {
                return false;
            }
            if (pat[p] == '[') {
                if (str[s] == '/' || !class_match(pat, p, str[s])) {
                    return false;
                }
                ++s;
                literal = false;
                continue;
            }
            if (pat[p] == '?') {
                if (str[s] == '/') {
                    return false;
                }
                literal = false;
            } else if (pat[p] != str[s]) {
                return false;
            }
            ++p;
            ++s;
        }
        if (s == str.size()) {
            return true;
        }
        return literal && s > 0 && (str[s] == '/' || (pat.ends_with('/') && str[s - 1] == '/'));
    }

    std::string_view pat_;
    std::string_view str_;
    Matcher* outer_; // none: of the whole pattern
    std::size_t joined_;
    std::size_t rest_;
    std::vector<bool> failed_;
};

bool match_from(std::string_view pat, std::string_view str, bool literal) {
    return Matcher(pat, str).run(0, 0, literal);
}

std::string_view strip_dot_slash(std::string_view s) {
    while (s.starts_with("./")) {
        s.remove_prefix(2);
    }
    return s;
}

} // namespace

bool glob_match_anchored(std::string_view pattern, std::string_view path) {
    return match_from(strip_dot_slash(pattern), strip_dot_slash(path), true);
}

bool glob_match(std::string_view pattern, std::string_view path) {
    pattern = strip_dot_slash(pattern);
    path = strip_dot_slash(path);
    if (match_from(pattern, path, true)) {
        return true;
    }
    // A slashless pattern (`*.ts`) also matches the basename at any depth. A pattern with a
    // literal `/` can never match a basename, so trying it is only wasted work, never wrong.
    auto slash = path.rfind('/');
    return slash != std::string_view::npos && match_from(pattern, path.substr(slash + 1), false);
}

bool has_wildcard(std::string_view pattern) {
    return pattern.find_first_of("*?[{") != std::string_view::npos;
}

std::string_view literal_prefix(std::string_view pattern) {
    if (has_wildcard(pattern)) {
        pattern = pattern.substr(0, pattern.find_first_of("*?[{"));
        const auto slash = pattern.rfind('/');
        pattern = pattern.substr(0, slash == std::string_view::npos ? 0 : slash);
    }
    while (pattern.ends_with('/')) {
        pattern.remove_suffix(1);
    }
    return pattern;
}

namespace {

// ---- overlap: two patterns' automata walked side by side ----------------------------------------

using Bytes = std::bitset<256>;

Bytes any_byte() {
    return Bytes{}.set();
}

Bytes in_segment() {
    auto b = any_byte();
    b.reset(static_cast<unsigned char>('/'));
    return b;
}

Bytes one(char c) {
    Bytes b;
    b.set(static_cast<unsigned char>(c));
    return b;
}

// The bytes `[…]` at `p` takes, as class_match reads it; `p` ends past the `]`.
Bytes class_bytes(std::string_view pattern, std::size_t& p) {
    Bytes b;
    for (int c = 0; c < 256; ++c) {
        auto at = p;
        if (c != '/' && class_match(pattern, at, static_cast<char>(c))) {
            b.set(static_cast<std::size_t>(c));
        }
    }
    auto end = p;
    (void)class_match(pattern, end, 'a');
    p = end;
    return b;
}

// A brace-free pattern as an NFA, with the matcher's rules: `*` and `?` and classes stay in one
// segment, `**` crosses them, `**/` is zero or more whole directories, and a pattern without a
// wildcard also owns everything below the directory it names.
class Nfa {
public:
    struct Edge {
        Bytes on;
        std::size_t to = 0;
    };

    struct State {
        std::vector<Edge> edges;
        std::vector<std::size_t> eps;
        bool accept = false;
    };

    explicit Nfa(std::string_view pat) {
        auto cur = add();
        bool literal = true;
        std::size_t p = 0;
        while (p < pat.size()) {
            if (pat.substr(p, 2) == "**") {
                literal = false;
                p += 2;
                if (p < pat.size() && pat[p] == '/') {
                    ++p;
                    const auto after = add();
                    const auto dirs = add();
                    states_[cur].eps.push_back(after);
                    states_[cur].eps.push_back(dirs);
                    states_[dirs].edges.push_back({any_byte(), dirs});
                    states_[dirs].edges.push_back({one('/'), after});
                    cur = after;
                } else {
                    states_[cur].edges.push_back({any_byte(), cur});
                }
                continue;
            }
            if (pat[p] == '*') {
                literal = false;
                states_[cur].edges.push_back({in_segment(), cur});
                ++p;
                continue;
            }
            Bytes on;
            if (pat[p] == '[') {
                literal = false;
                on = class_bytes(pat, p);
            } else if (pat[p] == '?') {
                literal = false;
                on = in_segment();
                ++p;
            } else {
                on = one(pat[p]);
                ++p;
            }
            const auto next = add();
            states_[cur].edges.push_back({on, next});
            cur = next;
        }
        states_[cur].accept = true;
        if (literal && !pat.empty()) {
            const auto below = add();
            states_[cur].edges.push_back({pat.ends_with('/') ? any_byte() : one('/'), below});
            states_[below].edges.push_back({any_byte(), below});
            states_[below].accept = true;
        }
    }

    [[nodiscard]] const State& operator[](std::size_t i) const { return states_[i]; }

    [[nodiscard]] std::size_t size() const { return states_.size(); }

private:
    std::size_t add() {
        states_.emplace_back();
        return states_.size() - 1;
    }

    std::vector<State> states_;
};

// Breadth over the product automaton: a flat visited bitmap, one bit per state pair.
bool nfas_meet(const Nfa& a, const Nfa& b) {
    std::vector<bool> seen(a.size() * b.size(), false);
    std::vector<std::pair<std::size_t, std::size_t>> todo{{0, 0}};
    seen[0] = true;
    auto visit = [&](std::size_t x, std::size_t y) {
        if (auto bit = seen[(x * b.size()) + y]; !bit) {
            bit = true;
            todo.emplace_back(x, y);
        }
    };
    while (!todo.empty()) {
        const auto [x, y] = todo.back();
        todo.pop_back();
        const auto& sa = a[x];
        const auto& sb = b[y];
        if (sa.accept && sb.accept) {
            return true;
        }
        for (auto e : sa.eps) {
            visit(e, y);
        }
        for (auto e : sb.eps) {
            visit(x, e);
        }
        for (const auto& ea : sa.edges) {
            for (const auto& eb : sb.edges) {
                if ((ea.on & eb.on).any()) {
                    visit(ea.to, eb.to);
                }
            }
        }
    }
    return false;
}

// Every brace-free spelling of `pattern`, as the matcher tries them (an alternative joined to the
// rest); false once there are more than `cap`.
bool expand(std::string pattern, std::size_t cap, std::vector<std::string>& out) {
    for (std::size_t open = pattern.find('{'); open != std::string::npos;
         open = pattern.find('{', open + 1)) {
        auto g = brace_group(pattern, open);
        if (g.close == std::string_view::npos) {
            continue; // unbalanced: a literal brace
        }
        const auto head = pattern.substr(0, open);
        const auto rest = pattern.substr(g.close + 1);
        auto begin = open + 1;
        g.commas.push_back(g.close);
        for (auto end : g.commas) {
            if (!expand(head + pattern.substr(begin, end - begin) + rest, cap, out)) {
                return false;
            }
            begin = end + 1;
        }
        return true;
    }
    out.push_back(std::move(pattern));
    return out.size() <= cap;
}

} // namespace

std::optional<std::vector<std::string>> glob_alternatives(std::string_view pattern) {
    std::vector<std::string> out;
    if (!expand(std::string(strip_dot_slash(pattern)), kOverlapAlternatives, out)) {
        return std::nullopt;
    }
    return out;
}

bool glob_expands(std::string_view pattern) {
    return glob_alternatives(pattern).has_value();
}

std::optional<bool> globs_overlap(std::string_view a, std::string_view b) {
    const auto as = glob_alternatives(a);
    const auto bs = glob_alternatives(b);
    if (!as || !bs) {
        return std::nullopt;
    }
    std::vector<Nfa> bn;
    bn.reserve(bs->size());
    for (const auto& p : *bs) {
        bn.emplace_back(p);
    }
    for (const auto& p : *as) {
        const Nfa an(p);
        for (const auto& n : bn) {
            if (nfas_meet(an, n)) {
                return true;
            }
        }
    }
    return false;
}

} // namespace lol::agent
