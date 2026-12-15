#include "lol/agent/glob.hpp"

#include <string>
#include <vector>

namespace lol::agent {

namespace {

// `{a,b}` → every alternative, recursively; unbalanced braces stay literal.
void expand_braces(std::string_view pattern, std::vector<std::string>& out) {
    auto open = pattern.find('{');
    if (open == std::string_view::npos) {
        out.emplace_back(pattern);
        return;
    }
    int depth = 0;
    std::size_t close = std::string_view::npos;
    std::vector<std::size_t> commas;
    for (auto i = open; i < pattern.size(); ++i) {
        if (pattern[i] == '{') {
            ++depth;
        } else if (pattern[i] == '}' && --depth == 0) {
            close = i;
            break;
        } else if (pattern[i] == ',' && depth == 1) {
            commas.push_back(i);
        }
    }
    if (close == std::string_view::npos) {
        out.emplace_back(pattern);
        return;
    }
    auto head = pattern.substr(0, open);
    auto tail = pattern.substr(close + 1);
    auto begin = open + 1;
    commas.push_back(close);
    for (auto end : commas) {
        std::string alt(head);
        alt += pattern.substr(begin, end - begin);
        alt += tail;
        expand_braces(alt, out);
        begin = end + 1;
    }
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

// Recursive matcher: patterns are short, so backtracking per `*` is cheap and stays correct
// across nested stars (`**/x/*.ts`).
bool match_from(std::string_view pat, std::size_t p, std::string_view str, std::size_t s) {
    while (p < pat.size()) {
        if (pat.substr(p, 2) == "**") {
            auto q = p + 2;
            const bool dir_form = q < pat.size() && pat[q] == '/';
            if (dir_form) {
                ++q; // `**/` matches zero or more whole directories
            }
            for (auto k = s; k <= str.size(); ++k) {
                const bool boundary = !dir_form || k == s || str[k - 1] == '/';
                if (boundary && match_from(pat, q, str, k)) {
                    return true;
                }
            }
            return false;
        }
        if (pat[p] == '*') {
            for (auto k = s; k <= str.size(); ++k) {
                if (match_from(pat, p + 1, str, k)) {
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
            continue;
        }
        if (pat[p] == '?' ? str[s] == '/' : pat[p] != str[s]) {
            return false;
        }
        ++p;
        ++s;
    }
    return s == str.size();
}

bool match_one(std::string_view pat, std::string_view str) {
    return match_from(pat, 0, str, 0);
}

} // namespace

bool glob_match(std::string_view pattern, std::string_view path) {
    while (path.starts_with("./")) {
        path.remove_prefix(2);
    }
    while (pattern.starts_with("./")) {
        pattern.remove_prefix(2);
    }
    std::vector<std::string> alternatives;
    expand_braces(pattern, alternatives);
    auto slash = path.rfind('/');
    auto basename = slash == std::string_view::npos ? path : path.substr(slash + 1);
    for (const auto& alt : alternatives) {
        if (match_one(alt, path)) {
            return true;
        }
        // `src/net/` and `src/net` own everything below them, like `src/net/**`.
        std::string_view a = alt;
        if (a.ends_with('/')) {
            a.remove_suffix(1);
        }
        if (a.find_first_of("*?[") == std::string_view::npos && path.starts_with(a) &&
            path.size() > a.size() && path[a.size()] == '/') {
            return true;
        }
        if (alt.find('/') == std::string::npos && match_one(alt, basename)) {
            return true;
        }
    }
    return false;
}

} // namespace lol::agent
