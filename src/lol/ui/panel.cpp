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
    std::size_t name_w = 5;
    std::size_t model_w = 5;
    for (const auto& r : rows) {
        name_w = std::min(std::max(name_w, text::width(r.name)), kNameMax);
        model_w = std::min(std::max(model_w, text::width(r.model)), std::size_t{24});
    }

    struct Cells {
        std::string_view name, model, in, out, cached, cost, elapsed;
    };

    // Narrow terminals drop the token split first (cached, then in/out), then cost: time stays.
    std::size_t detail = 4; // 4 = in out cached cost, 3 = in out cost, 1 = cost, 0 = none
    const auto line = [&](std::string_view mark, const Cells& c) {
        auto l =
            std::format(" {} {}  {}", mark, text::fit(c.name, name_w), text::fit(c.model, model_w));
        if (detail >= 3) {
            l += " " + text::fit_right(c.in, 6) + " " + text::fit_right(c.out, 6);
        }
        if (detail >= 4) {
            l += " " + text::fit_right(c.cached, 6);
        }
        if (detail >= 1) {
            l += " " + text::fit_right(c.cost, 7);
        }
        l += " " + text::fit_right(c.elapsed, 6);
        return l;
    };
    const Cells header{.name = "agent",
                       .model = "model",
                       .in = "in",
                       .out = "out",
                       .cached = "cached",
                       .cost = "cost",
                       .elapsed = "time"};
    for (const auto d : {4UZ, 3UZ, 1UZ, 0UZ}) {
        detail = d;
        if (text::width(line(" ", header)) <= width) {
            break;
        }
    }
    const auto fit = [&](std::string l) {
        return text::width(l) > width ? text::truncate(text::strip_ansi(l), width) : l;
    };
    std::vector<std::string> out;
    out.reserve(rows.size() + 1);
    out.push_back(style.paint(Tone::dim, fit(line(" ", header))));
    for (const auto& r : rows) {
        const auto in = show::tokens(r.tokens_in);
        const auto o = show::tokens(r.tokens_out);
        const auto cached = show::tokens(r.tokens_cached);
        const auto cost = table_cell(r.cost_usd);
        const auto elapsed = show::duration(r.elapsed);
        out.push_back(fit(line(glyph(r.state, style),
                               {.name = r.name,
                                .model = r.model,
                                .in = in,
                                .out = o,
                                .cached = cached,
                                .cost = cost,
                                .elapsed = elapsed})));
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
    auto plain = text::sanitize(tool.name);
    if (!tool.summary.empty()) {
        plain += " " + text::sanitize(tool.summary);
    }
    std::ranges::replace(plain, '\n', ' ');
    const auto body = text::truncate(plain, width > 4 ? width - 4 : 0);
    const auto mark = tool.ok ? style.paint(Tone::green, "✓") : style.paint(Tone::red, "✗");
    return "  " + mark + " " + (tool.ok ? style.paint(Tone::dim, body) : body);
}

std::vector<std::string>
tool_detail(const ToolLine& tool, std::size_t width, std::size_t max_lines, const Style& style) {
    std::vector<std::string> out{tool_line(tool, width, style)};
    const auto indent = std::string(4, ' ');
    const auto cols = width > 4 ? width - 4 : 0;
    const auto emit = [&](std::string_view l) {
        out.push_back(indent + style.paint(Tone::dim, text::truncate(text::sanitize(l), cols)));
    };
    const std::string_view all = tool.output;
    const auto body = all.ends_with('\n') ? all.substr(0, all.size() - 1) : all;
    const auto count =
        body.empty() ? 0 : static_cast<std::size_t>(std::ranges::count(body, '\n')) + 1;
    if (count <= max_lines) {
        // Every line, blank ones too: `a\n\n` is `a` and an empty line.
        for (std::size_t at = 0, i = 0; i < count; ++i) {
            const auto nl = body.find('\n', at);
            emit(body.substr(at, nl == std::string_view::npos ? std::string_view::npos : nl - at));
            at = nl + 1;
        }
        return out;
    }
    // Only the shown head and tail are sliced out: a huge output is scanned, never split whole.
    const auto half = max_lines / 2;
    std::size_t at = 0;
    for (std::size_t i = 0; i < half; ++i) {
        const auto nl = body.find('\n', at);
        emit(body.substr(at, nl - at));
        at = nl + 1;
    }
    out.push_back(indent +
                  style.paint(Tone::dim, std::format("… {} more lines", count - (2 * half))));
    auto from = body.size();
    for (std::size_t i = 0; i < half; ++i) {
        from = body.rfind('\n', from - 1);
    }
    for (std::size_t i = 0; i < half; ++i) {
        const auto start = from + 1;
        const auto nl = body.find('\n', start);
        emit(
            body.substr(start, nl == std::string_view::npos ? std::string_view::npos : nl - start));
        from = nl;
    }
    return out;
}

} // namespace lol::ui
