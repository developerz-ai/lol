#include "lol/ui/panel.hpp"

#include "lol/ui/format.hpp"
#include "lol/ui/highlight.hpp"
#include "lol/ui/text.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace lol::ui {

namespace {

constexpr std::size_t kNameMax = 14;
constexpr std::size_t kNameWide = 28; // where the row has room to spare
constexpr std::size_t kModelMax = 32; // `router/gpt-6.2-sol[400k]`, `anthropic/claude-opus-5-5[1m]`
constexpr std::size_t kElapsedCols = 5;
constexpr std::size_t kTokenCols = 6;
constexpr std::size_t kActionMin = 8;
constexpr std::size_t kActionRoomy = 24; // what is left beyond this, a long name may have
constexpr std::size_t kActionMax = 60;   // a wide terminal keeps time and tokens near the action
constexpr std::size_t kSpeedMax = 8;     // `9.9k t/s`, `120k t/s`
constexpr double kSlowTps = 20;          // a reply slower than this reads yellow
constexpr std::chrono::seconds kLastLap{30}; // the clock of a race stands out from here on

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

// What a model wrote, made safe and kept on one row.
std::string one_line(std::string_view s) {
    auto out = text::sanitize(s);
    std::ranges::replace(out, '\n', ' ');
    return out;
}

// A context window as a row's brackets show it: `400k`, `1m`.
std::string window(std::uint64_t tokens) {
    auto out = show::tokens(tokens);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return std::tolower(c); });
    return out;
}

// A row's model in its parts: `router/` `gpt-6.2-sol` `[400k]` for `work.router/openai/gpt-6.2-sol`
// with a 400k window. The provider loses its profile (staff never crosses profiles, so it is
// noise); the model is its last part (show::model); the window is unknown → no brackets. The ref's
// shape is the config's (`[<profile>.]<provider>/<model>`), split here because `ui` sits below
// `config` (12-architecture § dependency rule).
struct RowModel {
    std::string provider, name, window;

    [[nodiscard]] std::string plain() const { return provider + name + window; }
};

RowModel row_model(const AgentRow& row) {
    const std::string_view ref = row.model;
    RowModel m{.provider = {}, .name = one_line(show::model(ref)), .window = {}};
    if (const auto slash = ref.find('/'); slash != std::string_view::npos) {
        auto provider = ref.substr(0, slash);
        if (const auto dot = provider.find('.'); dot != std::string_view::npos) {
            provider.remove_prefix(dot + 1);
        }
        m.provider = one_line(provider) + "/";
    }
    if (row.context_window > 0) {
        m.window = "[" + window(row.context_window) + "]";
    }
    return m;
}

// `router/gpt-6.2-sol[400k]` fitted to `cols`: provider and window dim, the model in an accent. A
// cut one is dim whole: its parts no longer line up.
std::string model_cell(const AgentRow& row, std::size_t cols, const Style& s) {
    const auto m = row_model(row);
    const auto plain = m.plain();
    const auto w = text::width(plain);
    if (w > cols) {
        return s.paint(Tone::dim, text::fit(plain, cols));
    }
    return s.paint(Tone::dim, m.provider) + s.paint(Tone::magenta, m.name) +
           s.paint(Tone::dim, m.window) + text::repeat(" ", cols - w);
}

// Output speed: `84 t/s` under 1000, then `1.4k t/s` under 10k, then `12k t/s`. Empty: unknown.
std::string speed(double tps) {
    if (!(tps > 0)) {
        return {};
    }
    const auto whole = std::llround(tps);
    if (whole < 1000) {
        return std::format("{} t/s", whole);
    }
    const auto tenths = std::llround(tps / 100.0); // in 0.1k
    if (tenths < 100) {
        return tenths % 10 == 0 ? std::format("{}k t/s", tenths / 10)
                                : std::format("{}.{}k t/s", tenths / 10, tenths % 10);
    }
    return std::format("{}k t/s", std::llround(tps / 1000.0));
}

// The widest `text_of(row)` among `rows`, at most `cap` columns: one column for every row.
template <class TextOf>
std::size_t column(std::span<const AgentRow* const> rows, TextOf text_of, std::size_t cap) {
    std::size_t cols = 0;
    for (const auto* r : rows) {
        cols = std::max(cols, text::width(text_of(*r)));
    }
    return std::min(cols, cap);
}

// `1st`, `2nd`, …
std::string ordinal(std::size_t n) {
    static constexpr std::array<std::string_view, 3> kEnds{"st", "nd", "rd"};
    return std::to_string(n) + std::string{n >= 1 && n <= kEnds.size() ? kEnds.at(n - 1) : "th"};
}

// What a row says its agent does. `lead` is the start of it that has a tone of its own.
struct Action {
    std::string lead{};
    std::string rest{};
    std::optional<Tone> tone{};

    [[nodiscard]] std::string cell(std::size_t cols, const Style& s) const {
        const auto shown = text::fit(text::truncate_path(lead + rest, cols), cols);
        return tone && shown.starts_with(lead) ? s.paint(*tone, lead) + shown.substr(lead.size())
                                               : shown;
    }
};

// `1:42 left · edit a.py`, `grading`, `green 0.21 s`, `1st · green 0.21 s`.
Action action_of(const AgentRow& row, std::chrono::steady_clock::time_point now) {
    using Is = RaceStand::Is;
    const auto does = one_line(row.action);
    if (!row.race) {
        return {.rest = does};
    }
    const auto& race = *row.race;
    const auto result = [&](std::string_view word, std::optional<Tone> tone) {
        const auto text = one_line(race.text);
        return Action{.lead = (race.place > 0 ? ordinal(race.place) + " · " : "") +
                              std::string{word} + (text.empty() ? "" : " " + text),
                      .tone = tone};
    };
    switch (race.is) {
    case Is::racing: {
        if (!race.until) {
            return {.rest = does};
        }
        const auto left = std::max(std::chrono::ceil<std::chrono::seconds>(*race.until - now),
                                   std::chrono::seconds{0});
        return {.lead = std::format("{}:{:02} left", left.count() / 60, left.count() % 60),
                .rest = does.empty() ? "" : " · " + does,
                .tone = left <= kLastLap ? std::optional{Tone::bold} : std::nullopt};
    }
    case Is::grading:
        return {.rest = "grading"};
    case Is::green:
        return result("green", Tone::green);
    case Is::red:
        return result("red", Tone::red);
    case Is::out:
        return result("out:", std::nullopt);
    }
    return {};
}

// The glyph's state: in a race it is how the entrant stands, not whether its agent has ended.
AgentState state_of(const AgentRow& row) {
    if (!row.race) {
        return row.state;
    }
    switch (row.race->is) {
    case RaceStand::Is::racing:
        return row.state;
    case RaceStand::Is::grading:
        return AgentState::waiting;
    case RaceStand::Is::green:
        return AgentState::done;
    case RaceStand::Is::red:
    case RaceStand::Is::out:
        return AgentState::failed;
    }
    return row.state;
}

// The columns every shown row shares.
struct Columns {
    std::size_t name = 0;
    std::size_t model = 0;
    std::size_t speed = 0; // 0: no row has one
};

constexpr std::size_t kTimesCols = 1 + kElapsedCols + 1 + kTokenCols;

// The columns of a row but for its name and its action.
std::size_t fixed_cols(const Columns& cols) {
    return 3 + (cols.model == 0 ? 0 : 3 + cols.model) + 3 + kTimesCols +
           (cols.speed == 0 ? 0 : 3 + cols.speed);
}

// How wide a name may get, where names of `kNameMax` at most take `usual`: what nothing else of the
// row needs. Which parts a row has (row_line) stays as with `usual`.
std::size_t name_cap(const Columns& cols, std::size_t usual, std::size_t width) {
    const auto fixed = fixed_cols(cols);
    auto rest = fixed + kActionRoomy;
    if (fixed + usual + kActionMin > width) { // no action
        rest = fixed - 3;
        if (rest + usual > width) { // and no speed
            rest = fixed_cols({.name = 0, .model = cols.model, .speed = 0}) - 3;
        }
    }
    return std::clamp(width - std::min(width, rest), kNameMax, kNameWide);
}

// ` ● name   provider/model[window]   action …   27m   239k · 84 t/s`. When the row is short the
// action goes first, then the speed, then the time and tokens, then the model: the name stays.
std::string row_line(const AgentRow& row,
                     std::chrono::steady_clock::time_point now,
                     const Columns& cols,
                     std::size_t width,
                     const Style& s) {
    const auto doing = action_of(row, now);
    const auto state = state_of(row);
    const auto times = s.paint(Tone::dim,
                               " " + text::fit_right(show::duration(row.elapsed), kElapsedCols) +
                                   " " + text::fit_right(show::tokens(row.tokens), kTokenCols));
    const std::size_t times_w = kTimesCols;
    const auto tps = speed(row.out_tps);
    const auto fast = s.paint(row.out_tps < kSlowTps ? Tone::yellow : Tone::green,
                              text::fit_right(tps, cols.speed));
    // A row without a speed ends at its tokens: no trailing blanks.
    const auto rate = tps.empty() ? std::string{} : s.paint(Tone::dim, " · ") + fast;
    const std::size_t rate_w = cols.speed == 0 ? 0 : 3 + cols.speed;
    const auto model = cols.model == 0 ? std::string{} : "   " + model_cell(row, cols.model, s);
    const std::size_t model_room = cols.model == 0 ? 0 : 3 + cols.model;
    const std::size_t named = 3 + cols.name + model_room;
    std::string line =
        " " + glyph(state, s) + " " + s.agent(row.name, text::fit(one_line(row.name), cols.name));
    const std::size_t fixed = fixed_cols(cols) + cols.name;
    if (fixed + kActionMin <= width) {
        const auto room = std::min(width - fixed, kActionMax);
        const auto action = doing.cell(room, s);
        line += model;
        line +=
            "   " + (state == AgentState::done && !row.race ? s.paint(Tone::dim, action) : action);
        return line + times + rate;
    }
    // Of a race the standing is what one looks for: it has the room of the time and the tokens.
    if (row.race && !(doing.lead + doing.rest).empty() && named + times_w <= width) {
        return line + model + text::repeat(" ", width - named - times_w + 1) +
               doing.cell(times_w - 1, s);
    }
    for (const auto right_w : {times_w + rate_w, times_w}) {
        if (named + right_w <= width) {
            line += model;
            line += text::repeat(" ", width - named - right_w);
            return line + times + (right_w == times_w ? std::string{} : rate);
        }
    }
    if (named <= width) {
        return line + model;
    }
    line = " " + glyph(state, s) + " " +
           s.agent(row.name, text::truncate(one_line(row.name), width > 3 ? width - 3 : 0));
    return text::width(line) > width ? text::truncate(text::strip_ansi(line), width) : line;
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
    // A clock is only fun beside the one that is already green: nobody goes while a race is on.
    const bool race_on = std::ranges::any_of(rows, [](const AgentRow& r) {
        return r.race &&
               (r.race->is == RaceStand::Is::racing || r.race->is == RaceStand::Is::grading);
    });
    std::vector<const AgentRow*> live;
    for (const auto& r : rows) {
        if ((race_on && r.race) || !folded(r, now)) {
            live.push_back(&r);
        }
    }
    const auto shown = live.size() > kPanelMaxRows ? kPanelMaxRows : live.size();
    const auto rows_shown = std::span{live}.first(shown);
    Columns cols{
        .name = 0,
        .model = column(
            rows_shown, [](const AgentRow& r) { return row_model(r).plain(); }, kModelMax),
        .speed = column(
            rows_shown, [](const AgentRow& r) { return speed(r.out_tps); }, kSpeedMax),
    };
    const auto name = [](const AgentRow& r) { return one_line(r.name); };
    cols.name = column(rows_shown, name, name_cap(cols, column(rows_shown, name, kNameMax), width));
    std::vector<std::string> out;
    out.reserve(shown + 1);
    for (std::size_t i = 0; i < shown; ++i) {
        out.push_back(row_line(*live[i], now, cols, width, style));
    }
    if (live.size() > shown) {
        out.push_back(style.paint(
            Tone::dim, text::truncate(std::format("   +{} more", live.size() - shown), width)));
    }
    return out;
}

std::vector<std::string>
agent_table(std::span<const AgentRow> rows, std::size_t width, const Style& style) {
    constexpr std::size_t kTableModelMax = 24;
    constexpr std::size_t kTimeCols = 6;
    std::size_t name_w = 5;
    std::size_t model_w = 5;
    for (const auto& r : rows) {
        name_w = std::min(std::max(name_w, text::width(one_line(r.name))), kNameMax);
        model_w = std::min(std::max(model_w, text::width(one_line(r.model))), kTableModelMax);
    }
    // A row wider than the terminal is cut plain: no escape is split, no glyph spills over.
    const auto clip = [&](std::string l) {
        return text::width(l) > width ? text::truncate(text::strip_ansi(l), width) : l;
    };

    struct Cells {
        std::string mark, name, model, in, out, cached, cost, elapsed;
    };

    std::vector<Cells> cells;
    cells.reserve(rows.size());
    for (const auto& r : rows) {
        cells.push_back({.mark = glyph(r.state, style),
                         .name = one_line(r.name),
                         .model = one_line(r.model),
                         .in = show::tokens(r.tokens_in),
                         .out = show::tokens(r.tokens_out),
                         .cached = show::tokens(r.tokens_cached),
                         .cost = table_cell(r.cost_usd),
                         .elapsed = show::duration(r.elapsed)});
    }
    const Cells header{.mark = " ",
                       .name = "agent",
                       .model = "model",
                       .in = "in",
                       .out = "out",
                       .cached = "cached",
                       .cost = "cost",
                       .elapsed = "time"};

    std::vector<std::string> out;
    // Wide: one row per agent, every column. The glyph is one of the measured columns.
    const auto wide = [&](const Cells& c) {
        return std::format(" {} {}  {} {} {} {} {} {}",
                           c.mark,
                           text::fit(c.name, name_w),
                           text::fit(c.model, model_w),
                           text::fit_right(c.in, 6),
                           text::fit_right(c.out, 6),
                           text::fit_right(c.cached, 6),
                           text::fit_right(c.cost, 7),
                           text::fit_right(c.elapsed, kTimeCols));
    };
    if (text::width(wide(header)) <= width) {
        out.push_back(style.paint(Tone::dim, wide(header)));
        for (const auto& c : cells) {
            out.push_back(wide(c));
        }
        return out;
    }

    // Narrow: the agent row keeps its name, then the model and the time while they fit; every
    // column that does not fit moves, labelled, onto continuation rows under the name.
    const std::size_t lead = 3; // ` ● `
    const bool model_inline = lead + name_w + 2 + model_w <= width;
    const bool time_inline =
        lead + name_w + (model_inline ? 2 + model_w : 0) + 1 + kTimeCols <= width;
    const auto agent_row = [&](const Cells& c) {
        auto l = std::format(" {} {}", c.mark, text::fit(c.name, name_w));
        if (model_inline) {
            l += "  " + text::fit(c.model, model_w);
        }
        if (time_inline) {
            l += " " + text::fit_right(c.elapsed, kTimeCols);
        }
        return clip(l);
    };
    out.push_back(style.paint(Tone::dim, agent_row(header)));
    const std::string indent(lead, ' ');
    for (const auto& c : cells) {
        out.push_back(agent_row(c));
        std::vector<std::pair<std::string_view, std::string_view>> more;
        if (!model_inline && !c.model.empty()) {
            more.emplace_back("model", c.model);
        }
        more.emplace_back("in", c.in);
        more.emplace_back("out", c.out);
        more.emplace_back("cached", c.cached);
        if (!c.cost.empty()) {
            more.emplace_back("cost", c.cost);
        }
        if (!time_inline) {
            more.emplace_back("time", c.elapsed);
        }
        if (width == 0) {
            continue; // nothing is visible; the agent row above is already empty
        }
        std::string row; // the continuation row being filled; empty: none yet
        for (const auto& [label, value] : more) {
            const auto cell = style.paint(Tone::dim, label) + " " + std::string{value};
            const auto cols = text::width(cell);
            if (!row.empty() && text::width(row) + 2 + cols <= width) {
                row += "  " + cell;
                continue;
            }
            if (!row.empty()) {
                out.push_back(std::exchange(row, {}));
            }
            if (lead + cols <= width) {
                row = indent + cell;
            } else if (cols <= width) {
                row = cell; // the indent gives way before the value does
            } else {
                // Wrapped plain (no style split across rows); a wide glyph wider than a 1-column
                // row is the only thing cut.
                auto parts = text::split_cols(std::string{label} + " " + std::string{value}, width);
                row = clip(std::move(parts.back()));
                parts.pop_back();
                std::ranges::transform(parts, std::back_inserter(out), clip);
            }
        }
        if (!row.empty()) {
            out.push_back(std::move(row));
        }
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
    const auto who = text::sanitize(tool.agent);
    auto plain = text::sanitize(tool.name);
    if (!tool.summary.empty()) {
        plain += " " + text::sanitize(tool.summary);
    }
    std::ranges::replace(plain, '\n', ' ');
    const auto who_w = who.empty() ? 0 : text::width(who) + 1;
    const auto room = width > 4 + who_w ? width - 4 - who_w : 0;
    const auto note = tool.note.empty() ? std::string{} : " " + text::sanitize(tool.note);
    const auto note_w = text::width(note);
    const auto body = note_w < room ? text::truncate_path(plain, room - note_w) + note
                                    : text::truncate(plain + note, room);
    const auto mark = tool.ok ? style.paint(Tone::green, "✓") : style.paint(Tone::red, "✗");
    const auto by = who.empty() ? std::string{} : style.agent(tool.agent, who) + " ";
    // A PR is what the user waits for: it reads as plainly as a failure.
    const bool quiet = tool.ok && tool.name != "PR";
    return "  " + mark + " " + by + (quiet ? style.paint(Tone::dim, body) : body);
}

std::string change_lines(std::string_view before, std::string_view after) {
    const auto was = text::lines(before);
    const auto is = text::lines(after);
    const auto shorter = std::min(was.size(), is.size());
    std::size_t head = 0;
    while (head < shorter && was[head] == is[head]) {
        ++head;
    }
    std::size_t tail = 0;
    while (tail < shorter - head && was[was.size() - 1 - tail] == is[is.size() - 1 - tail]) {
        ++tail;
    }
    std::string out;
    const auto add = [&out](char sign, std::string_view line) {
        out += sign;
        out += line;
        out += '\n';
    };
    if (head > 0) {
        add(' ', was[head - 1]);
    }
    for (auto i = head; i < was.size() - tail; ++i) {
        add('-', was[i]);
    }
    for (auto i = head; i < is.size() - tail; ++i) {
        add('+', is[i]);
    }
    return out;
}

std::vector<std::string>
tool_detail(const ToolLine& tool, std::size_t width, std::size_t max_lines, const Style& style) {
    std::vector<std::string> out{tool_line(tool, width, style)};
    const auto indent = std::string(4, ' ');
    const auto cols = width > 4 ? width - 4 : 0;
    const std::string_view all = tool.diff.empty() ? tool.output : tool.diff;
    const bool diff = !tool.diff.empty() || all.starts_with("@@ -") || all.contains("\n@@ -");
    Highlighter highlighter{diff ? "diff" : "text", style};
    const auto emit = [&](std::string_view l) {
        const auto row = text::truncate(text::sanitize(l), cols);
        auto shown = highlighter.line(row);
        out.push_back(indent + (shown == row ? style.paint(Tone::dim, row) : std::move(shown)));
    };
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
