#include "lol/prompt/library.hpp"

#include <algorithm>

namespace lol::prompt {

std::optional<std::string_view> Library::get(std::string_view path) const {
    auto it = std::ranges::find(entries_, path, &embedded::Entry::path);
    if (it == entries_.end()) {
        return std::nullopt;
    }
    return it->content;
}

std::vector<embedded::Entry> Library::under(std::string_view prefix) const {
    std::vector<embedded::Entry> out;
    for (const auto& e : entries_) {
        if (e.path.starts_with(prefix)) {
            out.push_back(e);
        }
    }
    return out;
}

} // namespace lol::prompt
