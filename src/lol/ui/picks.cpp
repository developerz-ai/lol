#include "lol/ui/picks.hpp"

#include "lol/ui/text.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace lol::ui {

namespace {

std::string one_line(std::string_view text) {
    auto out = text::sanitize(text);
    std::ranges::replace(out, '\n', ' ');
    return out;
}

} // namespace

bool PicksForm::key(PicksKey key) {
    auto& pick = picks_.at(row_);
    const auto row = row_;
    const auto chosen = pick.chosen;
    switch (key) {
    case PicksKey::up:
        row_ = row_ > 0 ? row_ - 1 : 0;
        return row_ != row;
    case PicksKey::down:
        row_ = std::min(row_ + 1, picks_.size() - 1);
        return row_ != row;
    case PicksKey::left:
    case PicksKey::right: {
        const bool had_own = !std::exchange(pick.own, {}).empty();
        if (!had_own) {
            pick.chosen = key == PicksKey::right ? std::min(chosen + 1, pick.options.size() - 1)
                          : chosen > 0           ? chosen - 1
                                                 : 0;
        }
        const bool acted = had_own || pick.chosen != chosen;
        pick.touched = pick.touched || acted;
        return acted;
    }
    case PicksKey::enter:
        for (auto& p : picks_) {
            p.touched = true;
        }
        accepted_ = true;
        return true;
    }
    return false;
}

void PicksForm::answer(std::string text) {
    auto& pick = picks_.at(row_);
    pick.own = std::move(text);
    pick.touched = true;
    accepted_ = picks_.size() == 1;
    row_ = std::min(row_ + 1, picks_.size() - 1);
}

bool PicksForm::choose(std::span<const std::size_t> options) {
    if (!std::ranges::equal(options, picks_, [](std::size_t option, const Pick& pick) {
            return option < pick.options.size();
        })) {
        return false;
    }
    for (std::size_t i = 0; i < picks_.size(); ++i) {
        picks_[i].chosen = options[i];
        picks_[i].own.clear();
        picks_[i].touched = true;
    }
    accepted_ = true;
    return true;
}

std::vector<std::string> PicksForm::render(std::size_t width,
                                           std::optional<std::chrono::seconds> left,
                                           const Style& style) const {
    const bool touched = std::ranges::any_of(picks_, &Pick::touched);
    const auto count = std::format("{} pick{}", picks_.size(), picks_.size() == 1 ? "" : "s");
    std::vector<std::string> out;
    out.push_back(
        style.paint(Tone::bold,
                    text::truncate(left ? std::format(" ? Before I start: {} ({} in {} s)",
                                                      count,
                                                      touched ? "accepting" : "defaults",
                                                      std::max<std::int64_t>(left->count(), 0))
                                        : std::format(" ? {}, when you are ready", count),
                                   width)));
    std::size_t q_cols = 0;
    for (const auto& p : picks_) {
        q_cols = std::max(q_cols, text::width(one_line(p.question)));
    }
    q_cols = std::min(q_cols, width / 2);
    for (std::size_t i = 0; i < picks_.size(); ++i) {
        const auto& p = picks_[i];
        const std::string lead = i == row_ ? " " + style.paint(Tone::cyan, "▸") + " " : "   ";
        const auto shown = [&](std::size_t o) {
            const auto option = one_line(p.options[o]);
            return p.own.empty() && o == p.chosen ? style.paint(Tone::bold, "▸ " + option)
                                                  : style.paint(Tone::dim, option);
        };
        auto line = lead + text::fit(one_line(p.question), q_cols);
        for (std::size_t o = 0; o < p.options.size(); ++o) {
            line += "   " + shown(o);
        }
        if (!p.own.empty()) {
            line += "   " + style.paint(Tone::bold, "▸ " + one_line(p.own));
        }
        // One row only when the question is whole on it.
        if (text::width(one_line(p.question)) <= q_cols && text::width(line) <= width) {
            out.push_back(std::move(line));
            continue;
        }
        // Too narrow for that: the whole question, and the answer under it.
        auto first = lead;
        for (const auto& part : text::wrap(one_line(p.question), width > 13 ? width - 3 : 10)) {
            out.push_back(std::exchange(first, "   ") + part);
        }
        out.push_back(
            "     " +
            style.paint(Tone::bold,
                        "▸ " + text::truncate(one_line(p.answer()), width > 22 ? width - 12 : 8)) +
            style.paint(Tone::dim,
                        p.own.empty() ? std::format("  {}/{}", p.chosen + 1, p.options.size())
                                      : ""));
    }
    if (const auto& why = picks_.at(row_).why; !why.empty()) {
        out.push_back(style.paint(Tone::dim, text::truncate("   why: " + one_line(why), width)));
    }
    out.push_back(style.paint(
        Tone::dim,
        text::truncate(std::format(" ←/→ choose{} · or type your own · Esc {}",
                                   picks_.size() == 1 ? " · Enter accepts"
                                                      : " · ↑/↓ next pick · Enter accepts all",
                                   left ? "pauses" : "stops"),
                       width)));
    return out;
}

} // namespace lol::ui
