#include "lol/ui/status.hpp"

#include "lol/ui/format.hpp"
#include "lol/ui/text.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>

namespace lol::ui {

namespace {

constexpr double kAlpha = 0.3;          // EWMA weight of the newest sample
constexpr double kProjectFrom = 0.2;    // projected cost shows from 20 % progress
constexpr std::size_t kGoalMin = 10;    // a goal cut below this says nothing: drop it
constexpr std::size_t kBuildCells = 9;  // the flight map's bar
constexpr std::size_t kNarrowCells = 4; // the bar when the row is tight

// What the flight map and the status line can both say.
enum class Fact : std::uint8_t { own, eta, prs, tokens, cost, fuel };

// A status field and how much it matters when the row is too narrow (0 = keep longest).
struct Field {
    std::string text;
    int priority;
    Fact fact = Fact::own;
};

std::string join(const std::vector<Field>& fields, const Style& style) {
    std::string out;
    const auto sep = style.paint(Tone::dim, " · ");
    for (const auto& f : fields) {
        if (!out.empty()) {
            out += sep;
        }
        out += f.text;
    }
    return out;
}

std::size_t joined_width(const std::vector<Field>& fields) {
    std::size_t w = 0;
    for (const auto& f : fields) {
        w += text::width(f.text);
    }
    return fields.empty() ? 0 : w + (3 * (fields.size() - 1));
}

// Drops the least important fields until `fields` fit in `room` columns.
void drop_to_fit(std::vector<Field>& fields, std::size_t room) {
    while (fields.size() > 1 && joined_width(fields) > room) {
        const auto worst = std::ranges::max_element(fields, {}, &Field::priority);
        fields.erase(worst);
    }
}

// `gpt-6.3-astra + glm (high)`: the models at work, and how much the run has them think.
std::string models_text(const RunView& run) {
    const auto& models = run.models;
    std::string out;
    for (auto it = models.begin(); it != models.end(); ++it) {
        if (std::find(models.begin(), it, *it) != it) {
            continue; // same model in two roles: name it once
        }
        if (!out.empty()) {
            out += " + ";
        }
        out += *it;
    }
    return out.empty() || run.effort.empty() ? out : out + " (" + run.effort + ")";
}

std::string tokens_text(const RunView& run) {
    auto out = show::tokens(run.tokens) + " tok";
    if (run.tokens_subs > 0) {
        out += " (subs " + show::tokens(run.tokens_subs) + ")";
    }
    return out;
}

// The money field: `$3.10`, on the map `~$3.10 → ~$7`; empty when the price is unknown.
std::string cost_text(const Cost& cost, bool on_map) {
    if (!cost.usd) {
        return {};
    }
    auto out = show::money(*cost.usd, on_map || cost.estimated);
    if (on_map && cost.projected_usd) {
        out += " → " + show::money_short(*cost.projected_usd, /*about=*/true);
    }
    return out;
}

std::string prs_text(const RunView& run) {
    return run.prs_opened > 0 ? std::format("PRs {}/{}", run.prs_merged, run.prs_opened) : "";
}

// Out of fuel, or its provider is down: nothing works until that is over.
bool stands_still(const RunView& run) {
    return !run.resumes_at.empty() || !run.waits_for.empty();
}

// Why nothing runs, in bold, beats what is left.
std::string fuel_text(const RunView& run, const Style& style) {
    if (!stands_still(run)) {
        return run.fuel;
    }
    return style.paint(Tone::bold,
                       run.waits_for.empty() ? "⏸ resumes " + run.resumes_at
                                             : "⏸ waiting for " + run.waits_for);
}

void add(std::vector<Field>& fields, std::string text, int priority, Fact fact = Fact::own) {
    if (!text.empty()) {
        fields.push_back({std::move(text), priority, fact});
    }
}

std::string stage_mark(const Stage& stage, std::size_t cells, const Style& style) {
    switch (stage.state) {
    case StageState::done:
        return style.paint(Tone::green, "✓");
    case StageState::ahead:
        return style.paint(Tone::dim, "○");
    case StageState::active:
        break;
    }
    const auto b = stage.total > 0 ? bar(stage.done, stage.total, cells) : bar(1, 3, 3);
    // The filled part in the accent colour, the rest dim.
    const auto split = b.find("░");
    if (split == std::string::npos) {
        return style.paint(Tone::cyan, b);
    }
    return style.paint(Tone::cyan, b.substr(0, split)) + style.paint(Tone::dim, b.substr(split));
}

std::string stages_text(const std::vector<Stage>& stages,
                        std::string_view link,
                        std::size_t cells,
                        const Style& style) {
    std::string out;
    for (const auto& s : stages) {
        if (!out.empty()) {
            out += style.paint(Tone::dim, link);
        }
        out += s.name;
        out += ' ';
        out += stage_mark(s, cells, style);
    }
    return out;
}

// The status line, without what the row above it has `told`.
std::string status_row(const RunView& run,
                       const std::vector<Field>& told,
                       std::size_t width,
                       const Style& style) {
    const auto is_told = [&told](Fact fact) {
        return std::ranges::contains(told, fact, &Field::fact);
    };
    std::vector<Field> fields;
    add(fields, models_text(run), 6);
    add(fields, show::duration(run.elapsed), 4);
    if (!run.plain) {
        add(fields, "ETA " + show::eta(run.eta, run.eta_range), 1, Fact::eta);
    }
    add(fields, prs_text(run), 2, Fact::prs);
    if (run.total > 0) {
        add(fields, std::format("{}/{} done", run.done, run.total), 3);
    }
    if (!is_told(Fact::tokens)) {
        add(fields, tokens_text(run), 0);
    } else if (run.tokens_subs > 0) {
        add(fields, "subs " + show::tokens(run.tokens_subs) + " tok", 5);
    }
    add(fields, cost_text(run.cost, false), 5, Fact::cost);
    if (stands_still(run)) {
        add(fields, fuel_text(run, style), 0, Fact::fuel);
    }
    std::erase_if(fields, [&](const Field& f) { return f.fact != Fact::own && is_told(f.fact); });
    if (run.compacting) {
        add(fields, "ctx ↻", 1);
    }

    const std::size_t room = width > 1 ? width - 1 : 0; // the leading space
    drop_to_fit(fields, room);
    const auto rest = joined_width(fields);
    if (!run.goal.empty() && rest + 3 + kGoalMin <= room) {
        const auto goal = text::truncate(text::sanitize(run.goal), room - rest - 3);
        fields.insert(fields.begin(), Field{.text = style.paint(Tone::bold, goal), .priority = 0});
    }
    auto line = " " + join(fields, style);
    if (text::width(line) > width) { // one field alone wider than the row: plain cut
        return text::truncate(text::strip_ansi(line), width);
    }
    return line;
}

struct MapRow {
    std::string line;
    std::vector<Field> told;
};

MapRow map_row(const RunView& run, std::size_t width, const Style& style) {
    std::vector<Field> right;
    add(right, "ETA " + show::eta(run.eta, run.eta_range), 0, Fact::eta);
    add(right, prs_text(run), 1, Fact::prs);
    add(right, show::tokens(run.tokens) + " tok", 0, Fact::tokens);
    add(right, cost_text(run.cost, true), 3, Fact::cost);
    add(right, fuel_text(run, style), 2, Fact::fuel);

    for (const auto& [link, cells] : {std::pair{std::string_view{" ── "}, kBuildCells},
                                      std::pair{std::string_view{" ─ "}, kNarrowCells}}) {
        const auto left = stages_text(run.stages, link, cells, style);
        const auto left_w = text::width(left);
        constexpr std::size_t kGap = 3;
        if (1 + left_w + kGap >= width) {
            continue;
        }
        auto fields = right;
        drop_to_fit(fields, width - 1 - left_w - kGap);
        if (1 + left_w + kGap + joined_width(fields) <= width) {
            auto line = " " + left + std::string(kGap, ' ') + join(fields, style);
            return {.line = std::move(line), .told = std::move(fields)};
        }
    }
    const auto left = stages_text(run.stages, " ─ ", kNarrowCells, style);
    if (1 + text::width(left) <= width) {
        return {.line = " " + left, .told = {}};
    }
    return {.line = text::truncate(" " + text::strip_ansi(left), width), .told = {}};
}

} // namespace

std::string bar(int done, int total, std::size_t cells) {
    if (total <= 0 || cells == 0) {
        return text::repeat("░", cells);
    }
    const auto clamped = std::clamp(done, 0, total);
    const auto filled = static_cast<std::size_t>(
        std::lround(static_cast<double>(clamped) * static_cast<double>(cells) / total));
    return text::repeat("━", filled) + text::repeat("░", cells - filled);
}

std::string status_line(const RunView& run, std::size_t width, const Style& style) {
    return status_row(run, {}, width, style);
}

std::vector<std::string> run_rows(const RunView& run,
                                  std::size_t width,
                                  const Style& style,
                                  std::optional<std::chrono::steady_clock::time_point> now) {
    std::string mark;
    if (now && width > 0 && !run.stalled) {
        constexpr std::array kFrames{"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
        const auto tick = now->time_since_epoch() / std::chrono::milliseconds{100};
        mark = style.paint(Tone::cyan, kFrames.at(static_cast<std::size_t>(tick) % kFrames.size()));
    }
    const auto room = mark.empty() ? width : width - 1;
    if (run.stages.empty()) {
        return {mark + status_line(run, room, style)};
    }
    auto [map, told] = map_row(run, width, style);
    return {std::move(map), mark + status_row(run, told, room, style)};
}

std::string idle_line(const RunView& run, std::size_t width, const Style& style) {
    // The model reads first; what was spent is secondary, so dim.
    const auto dim = [&style](std::string text) {
        return text.empty() ? text : style.paint(Tone::dim, text);
    };
    std::vector<Field> fields;
    add(fields, models_text(run), 1);
    add(fields, dim(tokens_text(run)), 0);
    add(fields, dim(cost_text(run.cost, false)), 2);
    if (stands_still(run)) {
        add(fields, fuel_text(run, style), 0);
    }
    drop_to_fit(fields, width > 1 ? width - 1 : 0);
    auto line = " " + join(fields, style);
    if (text::width(line) > width) {
        return text::truncate(text::strip_ansi(line), width);
    }
    return line;
}

std::string flight_map(const RunView& run, std::size_t width, const Style& style) {
    return run.stages.empty() ? std::string{} : map_row(run, width, style).line;
}

std::string paused_line(std::string_view goal, std::size_t width, const Style& style) {
    constexpr std::string_view kHead = " ⏸ paused";
    constexpr std::string_view kHint = " · your next line continues it, /clear drops it";
    const auto fixed = text::width(kHead) + text::width(kHint);
    std::string line = style.paint(Tone::bold, kHead);
    if (fixed + 3 + kGoalMin <= width) {
        line += " · " + text::truncate(text::sanitize(goal), width - fixed - 3);
    }
    if (fixed > width) {
        return text::truncate(text::strip_ansi(line) + std::string{kHint}, width);
    }
    return line + style.paint(Tone::dim, kHint);
}

void CostProjection::update(double usd_so_far, double progress) {
    if (progress < kProjectFrom || progress <= 0) {
        return;
    }
    const auto raw = usd_so_far / std::min(progress, 1.0);
    smoothed_ = smoothed_ ? (kAlpha * raw) + ((1 - kAlpha) * *smoothed_) : raw;
}

} // namespace lol::ui
