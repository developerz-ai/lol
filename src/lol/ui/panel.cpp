#include "lol/ui/panel.hpp"

#include "lol/ui/format.hpp"
#include "lol/ui/text.hpp"

#include <algorithm>
#include <format>

namespace lol::ui {

namespace {

constexpr std::size_t kNameMax = 14;
constexpr std::size_t kElapsedCols = 5;
constexpr std::size_t kTokenCols = 6;
constexpr std::size_t kActionMin = 8;
constexpr std::size_t kActionMax = 60; // a wide terminal keeps time and tokens near the action

std::string glyph(AgentState state, const Style& style) {
    switch (state) {
    case AgentState::working:
        return style.paint(Tone::cyan, "●");
    case AgentState::waiting:
        return style.paint(Tone::yellow, "◐");
    case AgentState::done:
        return style.paint(Tone::green, "✓");
    case AgentState::failed:
        return style.paint(Tone::red, "✗");
    }
    return " ";
}

std::size_t name_cols(std::span<const AgentRow* const> rows) {
    std::size_t cols = 0;
    for (const auto* r : rows) {
        cols = std::max(cols, text::width(r->name));
    }
    return std::min(cols, kNameMax);
}

std::string row_line(const AgentRow& row, std::size_t name_w, std::size_t width, const Style& s) {
    // ` ● name   action …   27m   239k`
    const auto right = " " + text::fit_right(show::duration(row.elapsed), kElapsedCols) + " " +
                       text::fit_right(show::tokens(row.tokens), kTokenCols);
    const std::size_t fixed = 3 + name_w + 3 + text::width(right);
    std::string line = " " + glyph(row.state, s) + " " + text::fit(row.name, name_w);
    if (fixed + kActionMin <= width) {
        const auto action = text::fit(row.action, std::min(width - fixed, kActionMax));
        line += "   " + (row.state == AgentState::done ? s.paint(Tone::dim, action) : action);
        line += s.paint(Tone::dim, right);
        return line;
    }
    if (3 + name_w + text::width(right) <= width) {
        line += text::repeat(" ", width - 3 - name_w - text::width(right));
        line += s.paint(Tone::dim, right);
        return line;
    }
    return " " + glyph(row.state, s) + " " + text::truncate(row.name, width > 3 ? width - 3 : 0);
}

std::string table_cell(std::optional<double> usd) {
    return usd ? show::money(*usd) : "";
}

} // namespace

bool folded(const AgentRow& row, std::chrono::steady_clock::time_point now) noexcept {
    return row.state == AgentState::done && row.finished_at && now - *row.finished_at > kDoneLinger;
}

std::vector<std::string> panel(std::span<const AgentRow> rows,
                               std::chrono::steady_clock::time_point now,
                               std::size_t width,
                               const Style& style) {
    std::vector<const AgentRow*> live;
    for (const auto& r : rows) {
        if (!folded(r, now)) {
            live.push_back(&r);
        }
    }
    const auto shown = live.size() > kPanelMaxRows ? kPanelMaxRows : live.size();
    const auto name_w = name_cols(std::span{live}.first(shown));
    std::vector<std::string> out;
    out.reserve(shown + 1);
    for (std::size_t i = 0; i < shown; ++i) {
        out.push_back(row_line(*live[i], name_w, width, style));
    }
    if (live.size() > shown) {
        out.push_back(style.paint(Tone::dim, std::format("   +{} more", live.size() - shown)));
    }
    return out;
}

std::vector<std::string>
agent_table(std::span<const AgentRow> rows, std::size_t width, const Style& style) {
    std::vector<const AgentRow*> all;
    for (const auto& r : rows) {
        all.push_back(&r);
    }
    const auto name_w = std::max<std::size_t>(name_cols(all), 5);
    std::size_t model_w = 5;
    for (const auto* r : all) {
        model_w = std::min(std::max(model_w, text::width(r->model)), std::size_t{24});
    }
    const auto line = [&](std::string_view mark,
                          std::string_view name,
                          std::string_view model,
                          std::string_view in,
                          std::string_view out,
                          std::string_view cached,
                          std::string_view cost,
                          std::string_view elapsed) {
        auto l = std::format(" {} {}  {}  {} {} {} {} {}",
                             mark,
                             text::fit(name, name_w),
                             text::fit(model, model_w),
                             text::fit_right(in, 6),
                             text::fit_right(out, 6),
                             text::fit_right(cached, 6),
                             text::fit_right(cost, 7),
                             text::fit_right(elapsed, 6));
        return text::width(l) > width ? text::truncate(text::strip_ansi(l), width) : l;
    };
    std::vector<std::string> out;
    out.push_back(
        style.paint(Tone::dim, line(" ", "agent", "model", "in", "out", "cached", "cost", "time")));
    for (const auto* r : all) {
        auto l = line(" ",
                      r->name,
                      r->model,
                      show::tokens(r->tokens_in),
                      show::tokens(r->tokens_out),
                      show::tokens(r->tokens_cached),
                      table_cell(r->cost_usd),
                      show::duration(r->elapsed));
        // Swap the placeholder mark for the coloured glyph (same width: one column).
        out.push_back(" " + glyph(r->state, style) + l.substr(2));
    }
    return out;
}

std::vector<std::string>
queued_rows(std::span<const std::string> queued, std::size_t width, const Style& style) {
    std::vector<std::string> out;
    const auto skip = queued.size() > kQueueMaxRows ? queued.size() - kQueueMaxRows : 0;
    if (skip > 0) {
        out.push_back(style.paint(Tone::dim, std::format("   +{} more queued", skip)));
    }
    const auto room = width > 11 ? width - 11 : 1; // " ⧗ queued  " takes 11
    for (auto i = skip; i < queued.size(); ++i) {
        auto one = text::sanitize(queued[i]);
        std::ranges::replace(one, '\n', ' ');
        out.push_back(style.paint(Tone::dim, " ⧗ queued  ") + text::truncate(one, room));
    }
    return out;
}

std::string tool_line(const ToolLine& tool, std::size_t width, const Style& style) {
    const auto plain = tool.name + (tool.summary.empty() ? "" : " " + tool.summary);
    const auto body = text::truncate(plain, width > 4 ? width - 4 : 0);
    const auto mark = tool.ok ? style.paint(Tone::green, "✓") : style.paint(Tone::red, "✗");
    return "  " + mark + " " + (tool.ok ? style.paint(Tone::dim, body) : body);
}

std::vector<std::string>
tool_detail(const ToolLine& tool, std::size_t width, std::size_t max_lines, const Style& style) {
    std::vector<std::string> out{tool_line(tool, width, style)};
    const auto all = text::lines(tool.output);
    const auto indent = std::string(4, ' ');
    const auto cols = width > 4 ? width - 4 : 0;
    const auto emit = [&](std::string_view l) {
        out.push_back(indent + style.paint(Tone::dim, text::truncate(text::strip_ansi(l), cols)));
    };
    if (all.size() <= max_lines) {
        std::ranges::for_each(all, emit);
        return out;
    }
    const auto half = max_lines / 2;
    std::for_each(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(half), emit);
    out.push_back(indent +
                  style.paint(Tone::dim, std::format("… {} more lines", all.size() - (2 * half))));
    std::for_each(all.end() - static_cast<std::ptrdiff_t>(half), all.end(), emit);
    return out;
}

} // namespace lol::ui
