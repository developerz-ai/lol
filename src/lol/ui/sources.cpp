#include "lol/ui/sources.hpp"

#include "lol/ui/format.hpp"
#include "lol/ui/text.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <format>
#include <tuple>
#include <utility>

namespace lol::ui {

namespace {

using Time = std::chrono::system_clock::time_point;

constexpr double kNearlySpent = 0.8; // from here a window comes first and says when it resets

struct Fact {
    std::string text;
    bool trouble = false; // accounts that serve nothing now
};

std::string_view window_word(std::string_view name) noexcept {
    // multi-ai-router's QuotaWindowKind.
    constexpr std::array<std::pair<std::string_view, std::string_view>, 6> kWords{{
        {"five_hour", "5h"},
        {"seven_day", "week"},
        {"seven_day_opus", "Opus week"},
        {"seven_day_sonnet", "Sonnet week"},
        {"overage", "extra usage"},
        {"spend_limit", "spend limit"},
    }};
    const auto* const known =
        std::ranges::find(kWords, name, &std::pair<std::string_view, std::string_view>::first);
    return known == kWords.end() ? name : known->second;
}

// 100% is all of it: 99.6% still serves.
int percent(double used) {
    return used >= 1 ? 100 : std::min(static_cast<int>(std::lround(used * 100)), 99);
}

std::string until(std::optional<Time> back, Time now) {
    return back && *back > now ? show::day_hm(*back, now) : std::string{};
}

// When a budget of a month starts anew: by the day once it is far, `1 Jan`.
std::string new_budget(std::optional<Time> resets, Time now) {
    if (!resets || *resets - now < std::chrono::days{6}) {
        return until(resets, now);
    }
    const auto t = std::chrono::system_clock::to_time_t(*resets);
    std::tm day{};
    ::localtime_r(&t, &day);
    std::array<char, 16> month{};
    const auto n = std::strftime(month.data(), month.size(), "%b", &day);
    return std::format("{} {}", day.tm_mday, std::string_view{month.data(), n});
}

bool has_money(const SourceWindow& w) noexcept {
    return w.limit_usd && w.left_usd.value_or(0) > 0;
}

// `$185 of $200 left`.
std::string money_left(double left, double limit) {
    return std::format("{} of {} left", left > 0 ? show::money(left) : "$0", show::price(limit));
}

// What keeps accounts from serving: first what only the user can mend.
std::vector<Fact> troubles(const SourceFacts& s, Time now) {
    std::vector<Fact> out;
    // One trouble for all of them needs no number.
    const auto add = [&](int count, std::string_view all, std::string some) {
        if (count > 0) {
            out.push_back(
                {.text = count >= s.accounts ? std::string{all} : std::format("{} {}", count, some),
                 .trouble = true});
        }
    };
    const auto back = until(s.back_at, now);
    add(s.needs_login, "needs login", s.needs_login == 1 ? "needs login" : "need login");
    add(s.exhausted, "out of credit", "out of credit");
    add(s.cooling,
        back.empty() ? "cooling" : "cooling until " + back,
        back.empty()     ? "cooling"
        : s.cooling == 1 ? "cooling until " + back
                         : "cooling, first back " + back);
    add(s.disabled, "disabled", "disabled");
    return out;
}

std::string window_text(const SourceWindow& w, bool first, Time now) {
    const bool money = w.limit_usd && w.left_usd;
    auto out = money ? money_left(*w.left_usd, *w.limit_usd)
                     : std::format("{} {}%{}",
                                   window_word(show::one_line(w.name)),
                                   percent(w.used),
                                   first ? " used" : "");
    const auto resets =
        money || w.name == "spend_limit" ? new_budget(w.resets_at, now) : until(w.resets_at, now);
    if (!resets.empty() && (money || first || w.used >= kNearlySpent)) {
        out += ", resets " + resets;
    }
    return out;
}

std::string today_text(const SourceFacts& s) {
    if (s.cost_today && *s.cost_today > 0 && s.billing != "subscription") {
        return show::money(*s.cost_today) + " today";
    }
    return s.tokens_today > 0
               ? show::tokens(static_cast<std::uint64_t>(s.tokens_today)) + " tok today"
               : std::string{};
}

// How it stands comes first, whatever else is known.
std::vector<Fact> facts(const SourceFacts& s, Time now) {
    std::vector<Fact> out;
    if (s.accounts > 0) {
        auto bad = troubles(s, now);
        if (std::max({s.cooling, s.exhausted, s.needs_login, s.disabled}) < s.accounts) {
            out.push_back({.text = s.accounts == 1 && s.ready == 1
                                       ? "ready"
                                       : std::format("{} of {} ready", s.ready, s.accounts)});
        }
        std::ranges::move(bad, std::back_inserter(out));
    }
    std::vector<const SourceWindow*> windows;
    for (const auto& w : s.windows) {
        if (std::isfinite(w.used) && w.used >= 0) {
            windows.push_back(&w);
        }
    }
    std::ranges::stable_partition(windows, [](const auto* w) { return w->used >= kNearlySpent; });
    for (const auto* w : windows) {
        out.push_back({.text = window_text(*w, w == windows.front(), now)});
    }
    if (auto today = today_text(s); !today.empty()) {
        out.push_back({.text = std::move(today)});
    }
    return out;
}

std::string painted(const Fact& fact, std::string_view text, const Style& style) {
    return style.paint(fact.trouble ? Tone::bold : Tone::dim, text);
}

// The facts in rows of at most `cols` columns: broken between two of them, or between the words of
// one that is wider than a row.
std::vector<std::string>
in_rows(std::span<const Fact> facts, std::size_t cols, const Style& style) {
    std::vector<std::string> out;
    std::size_t used = 0; // of the last row
    for (const auto& fact : facts) {
        const auto wide = text::width(fact.text);
        if (!out.empty() && used + 3 + wide <= cols) {
            out.back() += style.paint(Tone::dim, " · ") + painted(fact, fact.text, style);
            used += 3 + wide;
            continue;
        }
        for (const auto& row : text::wrap(fact.text, cols)) {
            out.push_back(painted(fact, row, style));
            used = text::width(row);
        }
    }
    return out;
}

std::string title_of(std::string_view billing) {
    return billing.empty() ? "pool" : show::one_line(billing_title(billing));
}

} // namespace

std::string_view source_name(std::string_view id) noexcept {
    // multi-ai-router's ProviderId (packages/core/src/domain/provider.ts). How it is paid stands
    // beside the name, so it is not in it.
    constexpr std::array<std::pair<std::string_view, std::string_view>, 20> kNames{{
        {"anthropic-oauth", "Claude"},
        {"anthropic-api", "Anthropic"},
        {"openai-oauth", "ChatGPT"},
        {"openai-api", "OpenAI"},
        {"openrouter", "OpenRouter"},
        {"zai", "z.ai"},
        {"kimi", "Kimi"},
        {"minimax", "MiniMax"},
        {"gemini", "Gemini"},
        {"groq", "Groq"},
        {"deepseek", "DeepSeek"},
        {"xai", "xAI"},
        {"mistral", "Mistral"},
        {"together", "Together"},
        {"cerebras", "Cerebras"},
        {"kilo", "Kilo"},
        {"nvidia", "NVIDIA"},
        {"opencode-go", "OpenCode Go"},
        {"opencode-oauth", "OpenCode"},
        {"ollama", "Ollama"},
    }};
    const auto* const known =
        std::ranges::find(kNames, id, &std::pair<std::string_view, std::string_view>::first);
    return known == kNames.end() ? id : known->second;
}

std::string_view billing_word(std::string_view billing) noexcept {
    return billing == "metered" ? "API" : billing;
}

std::string_view served_by(std::string_view billing, std::string_view source) noexcept {
    if (billing == "subscription") {
        return "sub";
    }
    if (billing == "metered") {
        return source.empty() ? "api" : source;
    }
    return billing == "free" ? billing : source;
}

std::string_view billing_title(std::string_view billing) noexcept {
    return billing == "subscription" ? "subscriptions" : billing_word(billing);
}

int billing_rank(std::string_view billing) noexcept {
    constexpr std::array<std::string_view, 3> kOrder{"subscription", "metered", "free"};
    return static_cast<int>(std::ranges::find(kOrder, billing) - kOrder.begin());
}

std::string source_state(const SourceFacts& source, Time now) {
    auto all = facts(source, now);
    // What is left of its budget says that it is ready.
    if (source.accounts == 1 && source.ready == 1 &&
        std::ranges::any_of(source.windows, [](const auto& w) { return has_money(w); })) {
        all.erase(all.begin());
    }
    std::string out;
    for (const auto& fact : all) {
        out += (out.empty() ? "" : " · ") + fact.text;
    }
    return out;
}

std::vector<std::string>
source_rows(std::span<const SourceFacts> sources, Time now, std::size_t width, const Style& style) {
    constexpr std::size_t kNameMax = 24;
    constexpr std::size_t kRestMin = 26; // `5h 38% used, resets 14:05` stays whole beside the rest

    struct Row {
        const SourceFacts* source;
        std::string name;
        std::vector<Fact> facts;
    };

    std::vector<Row> rows;
    std::size_t name_cols = 0;
    std::size_t state_cols = 0; // how it stands, a column of its own
    for (const auto& s : sources) {
        rows.push_back(
            {.source = &s, .name = show::one_line(source_name(s.id)), .facts = facts(s, now)});
        name_cols = std::max(name_cols, std::min(text::width(rows.back().name), kNameMax));
        if (!rows.back().facts.empty()) {
            state_cols = std::max(state_cols, text::width(rows.back().facts.front().text));
        }
    }
    std::ranges::stable_sort(rows, {}, [](const Row& r) {
        return std::tuple{billing_rank(r.source->billing), title_of(r.source->billing), r.name};
    });
    const auto lead = 3 + name_cols + 3;
    const bool columns = lead + state_cols + 3 + kRestMin <= width;

    std::vector<std::string> out;
    std::string group;
    for (const auto& row : rows) {
        if (const auto title = title_of(row.source->billing); title != group) {
            out.push_back(
                " " + style.paint(Tone::bold, text::truncate(title, width > 1 ? width - 1 : 1)));
            group = title;
        }
        if (row.facts.empty() || !columns) {
            out.push_back("   " + text::truncate(row.name, width > 3 ? width - 3 : 1));
            for (const auto& more : in_rows(row.facts, width > 5 ? width - 5 : 1, style)) {
                out.push_back("     " + more);
            }
            continue;
        }
        const auto& state = row.facts.front();
        auto line = "   " + text::fit(row.name, name_cols) + "   " +
                    (state.trouble ? style.paint(Tone::bold, state.text) : state.text);
        const auto rest =
            in_rows(std::span{row.facts}.subspan(1), width - lead - state_cols - 3, style);
        if (!rest.empty()) {
            line += std::string(state_cols - text::width(state.text) + 3, ' ') + rest.front();
        }
        out.push_back(std::move(line));
        for (std::size_t i = 1; i < rest.size(); ++i) {
            out.push_back(std::string(lead + state_cols + 3, ' ') + rest[i]);
        }
    }
    return out;
}

} // namespace lol::ui
