#include "lol/tools/web/http.hpp"

#include <algorithm>
#include <cctype>

namespace lol::tools::web {

namespace {

bool iequals(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) ==
               std::tolower(static_cast<unsigned char>(y));
    });
}

} // namespace

std::string HttpResponse::header(std::string_view name) const {
    const auto it =
        std::ranges::find_if(headers, [name](const auto& h) { return iequals(h.first, name); });
    return it == headers.end() ? std::string() : it->second;
}

std::vector<std::string> HttpResponse::headers_named(std::string_view name) const {
    std::vector<std::string> out;
    for (const auto& [k, v] : headers) {
        if (iequals(k, name)) {
            out.push_back(v);
        }
    }
    return out;
}

} // namespace lol::tools::web
