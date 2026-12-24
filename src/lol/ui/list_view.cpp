#include "lol/ui/list_view.hpp"

namespace lol::ui {

namespace {

using Kind = ListLine::Kind;

ListView fit(std::span<const ListLine> lines, std::size_t marked, std::size_t rows) {
    const bool more_below =
        rows > 2 && marked + 1 < lines.size() && lines[marked + 1].kind == Kind::more;
    const auto until = marked + (more_below ? 2 : 1);
    auto next = until > rows ? until - rows : 0;
    ListView view;
    if (rows > 1 && lines.front().kind == Kind::heading && lines[next].kind != Kind::heading) {
        ++next; // for the heading of what is in view, unless another group starts right here
        if (lines[next].kind != Kind::heading) {
            view.lines.push_back({.kind = Kind::heading, .group = lines[next].group});
        }
    }
    for (; next < lines.size() && view.lines.size() < rows; ++next) {
        view.lines.push_back(lines[next]);
    }
    view.below = lines.subspan(next);
    return view;
}

} // namespace

ListView lines_in_view(std::span<const ListLine> lines, std::size_t marked, std::size_t rows) {
    if (lines.empty()) {
        return {};
    }
    auto view = fit(lines, marked, rows);
    return view.below.empty() || rows <= 2 ? view : fit(lines, marked, rows - 1);
}

} // namespace lol::ui
