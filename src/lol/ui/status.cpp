#include "lol/ui/status.hpp"

#include "lol/ui/format.hpp"
#include "lol/ui/text.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace lol::ui {

namespace {

constexpr double kAlpha = 0.3;          // EWMA weight of the newest sample
constexpr double kProjectFrom = 0.2;    // projected cost shows from 20 % progress
constexpr std::size_t kGoalMin = 10;    // a goal cut below this says nothing: drop it
constexpr std::size_t kBuildCells = 9;  // the flight map's bar
constexpr std::size_t kNarrowCells = 4; // the bar when the row is tight

// A status field and how much it matters when the row is too narrow (0 = keep longest).
struct Field {
    std::string text;
    int priority;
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

std::string models_text(const std::vector<std::string>& models) {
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
    return out;
}

std::string tokens_text(const RunView& run) {
    auto out = show::tokens(run.tokens) + " tok";
    if (run.tokens_subs > 0) {
        out += " (subs " + show::tokens(run.tokens_subs) + ")";
    }
    return out;
}

// The money field: `$3.10` priced, `sub ≈ $9 API` on a subscription, empty when unknown.
std::string cost_text(const Cost& cost, bool approximate) {
    if (cost.subscription) {
        std::string out = "sub";
        if (cost.api_usd) {
            out += " ≈ " + show::money_short(*cost.api_usd) + " API";
        }
        return out;
    }
    if (!cost.usd) {
        return {};
    }
    std::string out = (approximate ? "~" : "") + show::money(*cost.usd);
    if (approximate && cost.projected_usd) {
        out += " → ~" + show::money_short(*cost.projected_usd);
    }
    return out;
}

std::string fuel_text(const Fuel& fuel) {
    struct Visit {
        std::string operator()(std::monostate /*none*/) const { return {}; }

        std::string operator()(const PoolFuel& f) const {
            return std::format("pool {}/{} ready", f.ready, f.total);
        }

        std::string operator()(const CreditFuel& f) const {
            return "OR " + show::money_short(f.usd) + " left";
        }

        std::string operator()(const PercentFuel& f) const {
            return std::format("{}% left", f.percent);
        }

        std::string operator()(const PausedFuel& f) const { return "⏸ resumes " + f.resumes_at; }
    };

    return std::visit(Visit{}, fuel);
}

void add(std::vector<Field>& fields, std::string text, int priority) {
    if (!text.empty()) {
        fields.push_back({std::move(text), priority});
    }
}

std::string stage_mark(const Stage& stage, std::size_t cells, const Style& style) {
    switch (stage.state) {
    case StageState::done:
        return style.paint(Tone::green, "✓");
    case StageState::failed:
        return style.paint(Tone::red, "✗");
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
    std::vector<Field> fields;
    add(fields, models_text(run.models), 6);
    add(fields, show::duration(run.elapsed), 4);
    add(fields, "ETA " + show::eta(run.eta), 1);
    if (run.prs_planned > 0) {
        add(fields, std::format("PRs {}/{}", run.prs_merged, run.prs_planned), 2);
    }
    if (run.total > 0) {
        add(fields, std::format("{}/{} done", run.done, run.total), 3);
    }
    add(fields, tokens_text(run), 0);
    add(fields, cost_text(run.cost, false), 5);
    if (const auto* paused = std::get_if<PausedFuel>(&run.fuel)) {
        add(fields, "⏸ resumes " + paused->resumes_at, 0);
    }
    if (run.compacting) {
        add(fields, "ctx ↻", 1);
    }

    const std::size_t room = width > 1 ? width - 1 : 0; // the leading space
    drop_to_fit(fields, room);
    const auto rest = joined_width(fields);
    if (!run.goal.empty() && rest + 3 + kGoalMin <= room) {
        const auto goal = text::truncate(run.goal, room - rest - 3);
        fields.insert(fields.begin(), Field{.text = style.paint(Tone::bold, goal), .priority = 0});
    }
    auto line = " " + join(fields, style);
    if (text::width(line) > width) { // one field alone wider than the row: plain cut
        return text::truncate(text::strip_ansi(line), width);
    }
    return line;
}

std::string flight_map(const RunView& run, std::size_t width, const Style& style) {
    if (run.stages.empty()) {
        return {};
    }
    std::vector<Field> right;
    add(right, "ETA " + show::eta(run.eta), 0);
    if (run.prs_planned > 0) {
        add(right, std::format("PRs {} left", std::max(0, run.prs_planned - run.prs_merged)), 1);
    }
    add(right, show::tokens(run.tokens) + " tok", 0);
    add(right, cost_text(run.cost, true), 3);
    add(right, fuel_text(run.fuel), 2);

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
            return " " + left + std::string(kGap, ' ') + join(fields, style);
        }
    }
    const auto left = stages_text(run.stages, " ─ ", kNarrowCells, style);
    if (1 + text::width(left) <= width) {
        return " " + left;
    }
    return text::truncate(" " + text::strip_ansi(left), width);
}

std::string title(const RunView& run) {
    const std::string head = "lol · " + (run.project.empty() ? std::string{"lol"} : run.project);
    switch (run.state) {
    case RunState::done:
        return "✓ " + head + " · done";
    case RunState::failed:
        return "✗ " + head + " · failed";
    case RunState::blocked:
        return "⏸ " + head + " · " +
               (run.blocked_reason.empty() ? std::string{"blocked"} : run.blocked_reason);
    case RunState::paused:
        if (const auto* p = std::get_if<PausedFuel>(&run.fuel)) {
            return "⏸ " + head + " · resumes " + p->resumes_at;
        }
        return "⏸ " + head + " · paused";
    case RunState::running:
        break;
    }
    std::string out = head;
    const auto active = std::ranges::find(run.stages, StageState::active, &Stage::state);
    if (active != run.stages.end()) {
        out += " · " + active->name;
        if (active->total > 0) {
            out += std::format(" {}%",
                               std::clamp(active->done, 0, active->total) * 100 / active->total);
        }
    }
    if (run.eta) {
        out += " · " + show::eta(run.eta);
    }
    const auto left = run.prs_planned - run.prs_merged;
    if (run.prs_planned > 0 && left > 0) {
        out += std::format(" · {} PR{}", left, left == 1 ? "" : "s");
    }
    if (!run.cost.subscription && run.cost.usd) {
        out += " · ~" + show::money_short(*run.cost.usd);
    }
    return out;
}

void PaceEta::finished(std::chrono::seconds took) {
    const auto s = static_cast<double>(std::max<std::int64_t>(took.count(), 0));
    ewma_seconds_ = ewma_seconds_ ? (kAlpha * s) + ((1 - kAlpha) * *ewma_seconds_) : s;
}

std::optional<std::chrono::seconds> PaceEta::per_item() const {
    if (!ewma_seconds_) {
        return std::nullopt;
    }
    return std::chrono::seconds{std::llround(*ewma_seconds_)};
}

std::optional<std::chrono::seconds> PaceEta::eta(int items_left) const {
    if (!ewma_seconds_) {
        return std::nullopt;
    }
    return std::chrono::seconds{std::llround(*ewma_seconds_ * std::max(items_left, 0))};
}

void CostProjection::update(double usd_so_far, double progress) {
    if (progress < kProjectFrom || progress <= 0) {
        return;
    }
    const auto raw = usd_so_far / std::min(progress, 1.0);
    smoothed_ = smoothed_ ? (kAlpha * raw) + ((1 - kAlpha) * *smoothed_) : raw;
}

} // namespace lol::ui
