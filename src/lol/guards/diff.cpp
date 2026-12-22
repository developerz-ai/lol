#include "lol/guards/diff.hpp"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace lol::guards {

std::string git_path(std::string_view p) {
    if (p.size() < 2 || p.front() != '"' || p.back() != '"') {
        return std::string(p);
    }
    p = p.substr(1, p.size() - 2);
    std::string out;
    for (std::size_t i = 0; i < p.size(); ++i) {
        if (p[i] != '\\' || i + 1 == p.size()) {
            out.push_back(p[i]);
            continue;
        }
        const char e = p[++i];
        if (e >= '0' && e <= '7') {
            unsigned v = 0;
            std::size_t n = 0;
            for (; n < 3 && i < p.size() && p[i] >= '0' && p[i] <= '7'; ++n, ++i) {
                v = v * 8 + static_cast<unsigned>(p[i] - '0');
            }
            --i;
            out.push_back(static_cast<char>(v & 0xFFU));
            continue;
        }
        switch (e) {
        case 'n':
            out.push_back('\n');
            break;
        case 't':
            out.push_back('\t');
            break;
        case 'r':
            out.push_back('\r');
            break;
        case 'a':
            out.push_back('\a');
            break;
        case 'b':
            out.push_back('\b');
            break;
        case 'f':
            out.push_back('\f');
            break;
        case 'v':
            out.push_back('\v');
            break;
        default:
            out.push_back(e);
            break; // \" and \\ .
        }
    }
    return out;
}

std::pair<std::uint64_t, std::uint64_t> hunk_range(std::string_view s) {
    std::uint64_t start = 0;
    std::uint64_t count = 1;
    auto r = std::from_chars(s.data(), s.data() + s.size(), start);
    if (r.ptr != s.data() + s.size() && *r.ptr == ',') {
        (void)std::from_chars(r.ptr + 1, s.data() + s.size(), count);
    }
    return {start, count};
}

} // namespace lol::guards
