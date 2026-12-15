#include "lol/ui/pulse.hpp"

#include "lol/ui/format.hpp"
#include "lol/ui/text.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>

namespace lol::ui {

namespace {

constexpr std::size_t kLabelCols = 8; // `done    `, `ETA     `

// One line of plain text: model and tool text never carries escapes or newlines into a prompt.
std::string one_line(std::string_view s) {
    auto out = text::sanitize(s);
    std::ranges::replace(out, '\n', ' ');
    std::ranges::replace(out, '\t', ' ');
    return out;
}

std::string minutes_text(std::chrono::seconds d) {
    return std::format("{} min", std::chrono::duration_cast<std::chrono::minutes>(d).count());
}

template <class Range, class Fn>
std::string
joined(const Range& items, std::string_view sep, std::string_view none, const Fn& each) {
    std::string out;
    for (const auto& item : items) {
        if (!out.empty()) {
            out += sep;
        }
        out += one_line(each(item));
    }
    return out.empty() ? std::string{none} : out;
}

std::string pr_text(const PrState& pr) {
    auto s = std::format("#{} {}", pr.number, pr.state);
    if (!pr.ci.empty()) {
        s += " (CI " + pr.ci + ")";
    }
    return s;
}

std::string_view trim(std::string_view s) noexcept {
    const auto b = s.find_first_not_of(" \t\r");
    if (b == std::string_view::npos) {
        return {};
    }
    const auto e = s.find_last_not_of(" \t\r");
    return s.substr(b, e - b + 1);
}

bool starts_with_word(std::string_view line, std::string_view word) noexcept {
    if (line.size() < word.size()) {
        return false;
    }
    for (std::size_t i = 0; i < word.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(line[i])) != word[i]) {
            return false;
        }
    }
    return line.size() == word.size() || line[word.size()] == ' ' || line[word.size()] == '\t' ||
           line[word.size()] == ':';
}

std::string_view after_label(std::string_view line, std::string_view label) noexcept {
    line.remove_prefix(label.size());
    if (!line.empty() && line.front() == ':') {
        line.remove_prefix(1);
    }
    return trim(line);
}

// The first number at or after `pos`, with its end.
// No ETA part a model could mean is larger; bigger numbers are noise, and rejecting them keeps
// `hours · 60 + minutes` inside an int.
constexpr int kMaxEtaPart = 100'000;

std::optional<std::pair<int, std::size_t>> number_at(std::string_view s, std::size_t pos) {
    while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos])) == 0) {
        ++pos;
    }
    if (pos >= s.size()) {
        return std::nullopt;
    }
    int v = 0;
    const auto [ptr, ec] = std::from_chars(s.data() + pos, s.data() + s.size(), v);
    if (ec != std::errc{} || v > kMaxEtaPart) {
        return std::nullopt; // out of range: no estimate rather than overflowing arithmetic
    }
    return std::pair{v, static_cast<std::size_t>(ptr - s.data())};
}

// `~45 min (±15)`, `~1h 10 min`, `~2 h`: minutes, and the ± in minutes.
void parse_eta(std::string_view s, Pulse& pulse) {
    const auto tilde = s.find('~');
    if (tilde == std::string_view::npos) {
        return;
    }
    auto at = tilde + 1;
    while (at < s.size() && s[at] == ' ') {
        ++at;
    }
    if (at >= s.size() || std::isdigit(static_cast<unsigned char>(s[at])) == 0) {
        return; // the number must follow the tilde
    }
    const auto first = number_at(s, at);
    if (!first) {
        return;
    }
    auto rest = trim(s.substr(first->second));
    int minutes = first->first; // ≤ kMaxEtaPart · 60 + kMaxEtaPart: fits an int
    if (rest.starts_with('h')) {
        minutes *= 60;
        rest.remove_prefix(1);
        const auto more = trim(rest);
        if (!more.empty() && std::isdigit(static_cast<unsigned char>(more.front())) != 0) {
            const auto m = number_at(more, 0);
            if (!m) {
                return;
            }
            minutes += m->first;
        }
    }
    pulse.eta = std::chrono::minutes{minutes};
    const auto pm = s.find("±");
    if (pm != std::string_view::npos) {
        if (const auto r = number_at(s, pm); r && r->second - pm <= 6) {
            pulse.range = std::chrono::minutes{r->first};
        }
    }
}

std::uint64_t fnv(std::uint64_t h, std::string_view s) noexcept {
    for (const char c : s) {
        h ^= static_cast<unsigned char>(c);
        h *= 0x100000001b3ULL;
    }
    h ^= 0xFFU; // separator, so ("ab","c") ≠ ("a","bc")
    h *= 0x100000001b3ULL;
    return h;
}

std::string
labelled(std::string_view label, std::string_view body, std::size_t width, const Style& style) {
    const auto room = width > kLabelCols ? width - kLabelCols : 1;
    return style.paint(Tone::bold, text::fit(label, kLabelCols)) +
           text::truncate(one_line(body), room);
}

} // namespace

PromptVars pulse_vars(const PulseSnapshot& s) {
    PromptVars vars;
    vars.emplace_back("goal", one_line(s.goal));
    vars.emplace_back("done_when", joined(s.done_when, " · ", "none stated", [](const auto& d) {
                          return std::string{d.second ? "met: " : "open: "} + d.first;
                      }));
    vars.emplace_back("slices", joined(s.slices, " · ", "no plan slices", [](const auto& sl) {
                          return sl.first + " " + sl.second;
                      }));
    auto prs = joined(s.prs, " · ", "none opened yet", pr_text);
    if (s.prs_planned > 0) {
        prs += std::format(" · {} planned", s.prs_planned);
    }
    vars.emplace_back("prs", std::move(prs));
    vars.emplace_back("agents", joined(s.agents, " · ", "none", [](const auto& a) {
                          return a.first + ": " + a.second;
                      }));
    vars.emplace_back("recent", joined(s.recent, " ; ", "none", [](const auto& r) { return r; }));
    vars.emplace_back("elapsed", minutes_text(s.elapsed));
    vars.emplace_back("pace", joined(s.finished, ", ", "nothing finished yet", [](const auto& f) {
                          return f.first + " " + minutes_text(f.second);
                      }));
    return vars;
}

std::uint64_t fingerprint(const PulseSnapshot& s) noexcept {
    std::uint64_t h = 0xcbf29ce484222325ULL;
    for (const auto& [item, met] : s.done_when) {
        h = fnv(fnv(h, item), met ? "1" : "0");
    }
    for (const auto& [name, status] : s.slices) {
        h = fnv(fnv(h, name), status);
    }
    for (const auto& pr : s.prs) {
        h = fnv(fnv(fnv(h, std::to_string(pr.number)), pr.state), pr.ci);
    }
    for (const auto& [item, took] : s.finished) {
        h = fnv(h, item);
    }
    return h;
}

std::expected<Pulse, Error> parse_pulse(std::string_view reply) {
    Pulse p;
    bool done = false;
    bool now = false;
    bool next = false;
    bool eta = false;
    for (const auto raw : text::lines(reply)) {
        const auto line = trim(raw);
        if (starts_with_word(line, "done")) {
            p.done = std::string{trim(one_line(after_label(line, "done")))};
            done = true;
        } else if (starts_with_word(line, "now")) {
            p.now = std::string{trim(one_line(after_label(line, "now")))};
            now = true;
        } else if (starts_with_word(line, "next")) {
            p.next = std::string{trim(one_line(after_label(line, "next")))};
            next = true;
        } else if (starts_with_word(line, "eta")) {
            parse_eta(after_label(line, "eta"), p);
            eta = true;
        }
    }
    if (!done || !now || !next || !eta) {
        return std::unexpected(
            Error{.code = Code::invalid,
                  .message = "the pulse reply is missing its done/now/next/ETA lines",
                  .fix = ""});
    }
    return p;
}

Pulse clamp_eta(Pulse pulse, std::optional<std::chrono::seconds> pace) {
    if (!pace || !pulse.eta) {
        return pulse;
    }
    const auto pace_min = static_cast<double>(pace->count()) / 60.0;
    const auto lo = std::chrono::minutes{static_cast<int>(std::floor(pace_min * 0.5))};
    const auto hi = std::chrono::minutes{static_cast<int>(std::ceil(pace_min * 2.0))};
    pulse.eta = std::clamp(*pulse.eta, lo, std::max(lo, hi));
    return pulse;
}

std::vector<std::string> render_pulse(const Pulse& pulse,
                                      const PulseSnapshot& snapshot,
                                      const PulseTotals& totals,
                                      std::string_view clock_hm,
                                      std::size_t width,
                                      const Style& style) {
    std::vector<std::string> out;
    const auto head = std::format("── {} · {} in ", clock_hm, minutes_text(snapshot.elapsed));
    const auto head_w = text::width(head);
    const auto rule = std::min<std::size_t>(width, 70);
    out.push_back(style.paint(Tone::dim,
                              head_w < rule ? head + text::repeat("─", rule - head_w)
                                            : text::truncate(head, width)));
    out.push_back(labelled("done", pulse.done, width, style));
    out.push_back(labelled("now", pulse.now, width, style));
    out.push_back(labelled("next", pulse.next, width, style));

    std::string eta = "?";
    if (pulse.eta) {
        eta = std::format("~{} min", pulse.eta->count());
        if (pulse.range) {
            eta += std::format(" (±{})", pulse.range->count());
        }
    }
    int merged = 0;
    int open = 0;
    std::string ci;
    for (const auto& pr : snapshot.prs) {
        if (pr.state == "merged") {
            ++merged;
        } else if (pr.state == "open") {
            ++open;
            if (!pr.ci.empty()) {
                ci = ci.empty() || ci == pr.ci ? pr.ci : "mixed";
            }
        }
    }
    eta += std::format(
        " · PRs {} merged / {} planned", merged, std::max(snapshot.prs_planned, merged + open));
    if (open > 0) {
        eta += std::format(" · {} open", open) + (ci.empty() ? "" : " (CI " + ci + ")");
    }
    eta += " · " + show::tokens(totals.tokens) + " tok";
    if (totals.tokens_subs > 0) {
        eta += " (subs " + show::tokens(totals.tokens_subs) + ")";
    }
    if (totals.cost_usd) {
        eta += " · " + show::money(*totals.cost_usd);
    }
    out.push_back(labelled("ETA", eta, width, style));
    return out;
}

bool PulseSchedule::due(std::chrono::seconds elapsed, std::uint64_t fingerprint) noexcept {
    if (elapsed < next_) {
        return false;
    }
    while (next_ <= elapsed) {
        next_ += every_;
    }
    if (last_ && *last_ == fingerprint) {
        return false;
    }
    last_ = fingerprint;
    return true;
}

} // namespace lol::ui
