#include "lol/guards/expand.hpp"

#include "lol/tools/walk.hpp"

#include <glob.h>

#include <cstdlib>
#include <span>
#include <utility>

namespace lol::guards {

std::optional<std::vector<std::string>> unfolded(std::string_view word) {
    auto each = tools::search::expand_braces(word);
    if (!each) {
        return std::nullopt;
    }
    for (auto& path : *each) {
        if (path == "~" || path.starts_with("~/")) {
            const char* home = std::getenv("HOME"); // NOLINT(concurrency-mt-unsafe): never set here
            path = (home == nullptr ? "" : home) + path.substr(1);
        }
    }
    return std::move(*each);
}

std::vector<std::string> globbed(const std::string& word, const std::filesystem::path& dir) {
    std::vector<std::string> out{word};
    if (word.find_first_of("*?[") == std::string::npos) {
        return out;
    }
    std::string pattern;
    if (!word.starts_with('/')) {
        for (const char c : dir.string() + "/") {
            if (std::string_view("*?[]\\").contains(c)) {
                pattern += '\\';
            }
            pattern += c;
        }
    }
    const auto own = word.starts_with('/') ? 0 : dir.string().size() + 1;
    glob_t found{};
    // Not thread-safe only where it looks up `~user`, which no flag here asks for.
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    if (::glob((pattern + word).c_str(), 0, nullptr, &found) == 0) {
        for (const char* const path : std::span(found.gl_pathv, found.gl_pathc)) {
            if (const auto name = std::string_view(path).substr(own); name != word) {
                out.emplace_back(name);
            }
        }
    }
    ::globfree(&found);
    return out;
}

} // namespace lol::guards
