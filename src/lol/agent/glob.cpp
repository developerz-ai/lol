#include "lol/agent/glob.hpp"

#include <string>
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
// reached (a fresh matcher over that text), so independent groups never multiply up front.
// `literal`: no wildcard so far; such a pattern also owns everything below the dir it names
// (`src/net` and `src/net/` match `src/net/a.cpp`, like `src/net/**`).
class Matcher {
public:
    Matcher(std::string_view pat, std::string_view str)
        : pat_(pat), str_(str), failed_((pat.size() + 1) * (str.size() + 1) * 2, false) {}

    bool run(std::size_t p, std::size_t s, bool literal) {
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
    bool step(std::size_t p, std::size_t s, bool literal) {
        const auto pat = pat_;
        const auto str = str_;
        while (p < pat.size()) {
            if (pat[p] == '{') {
                auto g = brace_group(pat, p);
                if (g.close != std::string_view::npos) {
                    auto rest = pat.substr(g.close + 1);
                    auto begin = p + 1;
                    g.commas.push_back(g.close);
                    for (auto end : g.commas) {
                        std::string next(pat.substr(begin, end - begin));
                        next += rest;
                        if (Matcher(next, str).run(0, s, literal)) {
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

} // namespace lol::agent
