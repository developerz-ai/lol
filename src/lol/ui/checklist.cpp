#include "lol/ui/checklist.hpp"

#include "lol/ui/text.hpp"

#include <algorithm>
#include <format>
#include <string_view>

namespace lol::ui {

namespace {

constexpr std::size_t kMostLines = 12; // of a short one, before its later groups fold

struct Count {
    std::size_t done = 0;
    std::size_t of = 0; // what was dropped does not count
    bool active = false;

    [[nodiscard]] bool finished() const { return of > 0 && done == of; }
};

Count count(const CheckGroup& group) {
    Count out;
    for (const auto& item : group.items) {
        out.of += item.state == CheckState::dropped ? 0 : 1;
        out.done += item.state == CheckState::done ? 1 : 0;
        out.active = out.active || item.state == CheckState::active;
    }
    return out;
}

std::string mark(CheckState state, const Style& style) {
    switch (state) {
    case CheckState::done:
        return style.paint(Tone::green, "✓");
    case CheckState::active:
        return style.paint(Tone::cyan, "▸");
    case CheckState::dropped:
        return style.paint(Tone::dim, "✗");
    case CheckState::open:
        break;
    }
    return "○";
}

std::string one_line(std::string_view text) {
    auto out = text::sanitize(text);
    std::ranges::replace(out, '\n', ' ');
    return out;
}

// ` · needs a, b`, or nothing.
std::string needs(const std::vector<std::string>& waits) {
    std::string out;
    for (const auto& w : waits) {
        out += (out.empty() ? " · needs " : ", ") + one_line(w);
    }
    return out;
}

std::string row(std::string_view indent,
                CheckState state,
                const std::string& text,
                std::size_t width,
                const Style& style) {
    const auto lead = indent.size() + 2; // the mark and a space
    return std::string{indent} + mark(state, style) + " " +
           text::truncate(text, width > lead ? width - lead : 1);
}

} // namespace

std::string done_of(std::size_t done, std::size_t of, std::size_t dropped) {
    auto out = dropped > 0 && done == of ? std::format("{} done", done)
                                         : std::format("{} of {} done", done, of);
    return dropped > 0 ? out + std::format(", {} dropped", dropped) : out;
}

std::vector<std::string> checklist(const std::vector<CheckGroup>& groups,
                                   bool whole,
                                   std::size_t width,
                                   const Style& style) {
    std::size_t done = 0;
    std::size_t of = 0;
    std::size_t items = 0;
    std::size_t prs = 0;
    std::size_t lines = 1;
    for (const auto& g : groups) {
        const auto c = count(g);
        done += c.done;
        of += c.of;
        items += g.items.size();
        prs += g.title.empty() ? 0UZ : 1UZ;
        lines += (g.title.empty() ? 0UZ : 1UZ) + (c.finished() ? 0UZ : g.items.size());
    }
    if (groups.empty()) {
        return {};
    }
    std::vector<std::string> out;
    std::string head = "plan";
    if (prs > 0) {
        head += std::format(" · {} PR{}", prs, prs == 1 ? "" : "s");
    }
    out.push_back(style.paint(Tone::bold,
                              text::truncate(head + " · " + done_of(done, of, items - of), width)));
    bool current_shown = false;
    for (const auto& g : groups) {
        const auto c = count(g);
        const bool finished = c.finished();
        if (!g.title.empty()) {
            auto title = std::format("{} · {}/{}", one_line(g.title), c.done, c.of);
            if (!g.landed.empty()) {
                title += " · " + one_line(g.landed);
            }
            if (!finished) {
                title += needs(g.waits);
            }
            const auto state = finished                 ? CheckState::done
                               : c.active || c.done > 0 ? CheckState::active
                               : c.of == 0              ? CheckState::dropped
                                                        : CheckState::open;
            out.push_back(row("", state, title, width, style));
        }
        const bool later = current_shown;
        current_shown = current_shown || !finished;
        if (!whole && !g.title.empty() && (finished || (later && lines > kMostLines))) {
            continue;
        }
        for (const auto& item : g.items) {
            auto text = one_line(item.text);
            if (item.state == CheckState::dropped) {
                text += ": " + (item.why.empty() ? "no reason given" : one_line(item.why));
            } else if (item.state != CheckState::done) {
                text += needs(item.waits);
            }
            out.push_back(row(g.title.empty() ? "" : "  ", item.state, text, width, style));
        }
    }
    return out;
}

} // namespace lol::ui
