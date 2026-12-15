#include "lol/ui/picker.hpp"

#include "lol/ui/format.hpp"
#include "lol/ui/text.hpp"

#include <climits>

#include <algorithm>
#include <array>
#include <format>
#include <span>
#include <tuple>
#include <utility>

namespace lol::ui {

namespace {

constexpr int kNone = INT_MIN / 2;
constexpr int kMatch = 16;
constexpr int kConsecutive = 4;
constexpr std::chrono::milliseconds kKeyWait{200};
constexpr std::size_t kPickerRows = 8;

char lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

int boundary_bonus(std::string_view s, std::size_t j) noexcept {
    if (j == 0) {
        return 10;
    }
    const char prev = s[j - 1];
    if (prev == '/') {
        return 9;
    }
    if (prev == '-' || prev == '_' || prev == ' ' || prev == '.' || prev == ':') {
        return 8;
    }
    if (prev >= 'a' && prev <= 'z' && s[j] >= 'A' && s[j] <= 'Z') {
        return 7;
    }
    return 0;
}

// Best alignment of one term: a Smith–Waterman-like pass, O(|term| × |candidate|).
std::optional<int> term_score(std::string_view term, std::string_view cand) {
    const auto m = term.size();
    const auto n = cand.size();
    if (m == 0) {
        return 0;
    }
    if (m > n) {
        return std::nullopt;
    }
    std::vector<int> prev(n, kNone);
    std::vector<int> cur(n, kNone);
    for (std::size_t j = 0; j < n; ++j) {
        if (lower(cand[j]) == lower(term[0])) {
            prev[j] = kMatch + boundary_bonus(cand, j);
        }
    }
    for (std::size_t i = 1; i < m; ++i) {
        std::ranges::fill(cur, kNone);
        int best_gap = kNone; // max over p ≤ j-2 of prev[p] + p
        for (std::size_t j = i; j < n; ++j) {
            if (j >= 2 && prev[j - 2] != kNone) {
                best_gap = std::max(best_gap, prev[j - 2] + static_cast<int>(j - 2));
            }
            if (lower(cand[j]) != lower(term[i])) {
                continue;
            }
            int best = kNone;
            if (prev[j - 1] != kNone) {
                best = prev[j - 1] + kConsecutive;
            }
            if (best_gap != kNone) {
                // A gap from p to j skips j-p-1 characters: 3 to open, 1 per extra character.
                best = std::max(best, best_gap - static_cast<int>(j) - 1);
            }
            if (best != kNone) {
                cur[j] = best + kMatch + boundary_bonus(cand, j);
            }
        }
        std::swap(prev, cur);
    }
    const auto top = std::ranges::max(prev);
    if (top == kNone) {
        return std::nullopt;
    }
    return top;
}

void append_utf8(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0U | (cp >> 6U));
        out += static_cast<char>(0x80U | (cp & 0x3FU));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0U | (cp >> 12U));
        out += static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU));
        out += static_cast<char>(0x80U | (cp & 0x3FU));
    } else {
        out += static_cast<char>(0xF0U | (cp >> 18U));
        out += static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU));
        out += static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU));
        out += static_cast<char>(0x80U | (cp & 0x3FU));
    }
}

void pop_utf8(std::string& s) {
    while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0U) == 0x80U) {
        s.pop_back();
    }
    if (!s.empty()) {
        s.pop_back();
    }
}

std::optional<std::size_t> digit(const Key& key) noexcept {
    if (key.kind == KeyKind::text && key.ch >= U'1' && key.ch <= U'9') {
        return static_cast<std::size_t>(key.ch - U'1');
    }
    return std::nullopt;
}

} // namespace

std::optional<int> fuzzy_score(std::string_view query, std::string_view candidate) {
    int total = 0;
    std::size_t i = 0;
    while (i < query.size()) {
        while (i < query.size() && query[i] == ' ') {
            ++i;
        }
        const auto end = std::min(query.find(' ', i), query.size());
        if (end > i) {
            const auto s = term_score(query.substr(i, end - i), candidate);
            if (!s) {
                return std::nullopt;
            }
            total += *s;
        }
        i = end;
    }
    return total;
}

std::vector<std::size_t>
fuzzy_filter(std::string_view query, std::span<const std::string> items, std::size_t limit) {
    std::vector<std::tuple<int, std::size_t, std::size_t>> scored; // -score, length, index
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (const auto s = fuzzy_score(query, items[i])) {
            scored.emplace_back(-*s, query.empty() ? 0 : items[i].size(), i);
        }
    }
    const auto k = std::min(limit, scored.size());
    std::ranges::partial_sort(scored, scored.begin() + static_cast<std::ptrdiff_t>(k));
    std::vector<std::size_t> out;
    out.reserve(k);
    for (std::size_t i = 0; i < k; ++i) {
        out.push_back(std::get<2>(scored[i]));
    }
    return out;
}

Picker::Picker(std::string title, std::vector<std::string> items, bool numbered)
    : title_(std::move(title)), items_(std::move(items)), numbered_(numbered) {
    refilter();
}

void Picker::refilter() {
    matches_ = fuzzy_filter(query_, items_, items_.size());
    cursor_ = 0;
}

FormState Picker::key(const Key& key) {
    switch (key.kind) {
    case KeyKind::text:
        if (const auto d = digit(key); numbered_ && query_.empty() && d && *d < items_.size()) {
            picked_ = d;
            return FormState::done;
        }
        append_utf8(query_, key.ch);
        refilter();
        return FormState::open;
    case KeyKind::backspace:
        pop_utf8(query_);
        refilter();
        return FormState::open;
    case KeyKind::up:
        cursor_ = cursor_ > 0 ? cursor_ - 1 : 0;
        return FormState::open;
    case KeyKind::down:
    case KeyKind::tab:
        if (cursor_ + 1 < matches_.size()) {
            ++cursor_;
        }
        return FormState::open;
    case KeyKind::enter:
        if (matches_.empty()) {
            return FormState::open;
        }
        picked_ = matches_[cursor_];
        return FormState::done;
    case KeyKind::esc:
    case KeyKind::ctrl_c:
    case KeyKind::ctrl_d:
        return FormState::cancelled;
    case KeyKind::left:
    case KeyKind::right:
    case KeyKind::other:
        return FormState::open;
    }
    return FormState::open;
}

std::vector<std::string>
Picker::render(std::size_t width, std::size_t max_rows, const Style& style) const {
    std::vector<std::string> out;
    out.push_back(" " + style.paint(Tone::bold, text::sanitize(title_)) + "  " +
                  style.paint(Tone::green, "❯") + " " +
                  text::truncate(text::sanitize(query_), width > 20 ? width - 20 : 1));
    if (matches_.empty()) {
        out.push_back(style.paint(Tone::dim, "   no match"));
        return out;
    }
    const auto rows = std::max<std::size_t>(max_rows, 1);
    const auto first = cursor_ >= rows ? cursor_ - rows + 1 : 0;
    const auto last = std::min(matches_.size(), first + rows);
    for (auto i = first; i < last; ++i) {
        const auto idx = matches_[i];
        const auto num = numbered_ ? std::format("{}  ", idx + 1) : std::string{};
        const auto room = width > 4 + num.size() ? width - 4 - num.size() : 1;
        const auto body = text::truncate(text::sanitize(items_[idx]), room);
        if (i == cursor_) {
            std::string line = " " + style.paint(Tone::cyan, "▸");
            line += " " + num;
            line += style.paint(Tone::bold, body);
            out.push_back(std::move(line));
        } else {
            std::string line = "   " + num;
            line += body;
            out.push_back(std::move(line));
        }
    }
    return out;
}

PicksForm::PicksForm(std::vector<Pick> picks) : picks_(std::move(picks)) {
}

bool PicksForm::acts(const Key& key) const noexcept {
    if (key.kind == KeyKind::text) {
        const auto d = digit(key);
        return d && *d < picks_.size();
    }
    return key.kind != KeyKind::backspace && key.kind != KeyKind::other;
}

FormState PicksForm::key(const Key& key) {
    // Only a key that does something counts as an answer: a stray one keeps the 60 s default.
    touched_ = touched_ || acts(key);
    if (picks_.empty()) {
        return key.kind == KeyKind::ctrl_c ? FormState::cancelled : FormState::done;
    }
    auto& pick = picks_[row_];
    switch (key.kind) {
    case KeyKind::left:
        pick.chosen = pick.chosen > 0 ? pick.chosen - 1 : 0;
        return FormState::open;
    case KeyKind::right:
        if (pick.chosen + 1 < pick.options.size()) {
            ++pick.chosen;
        }
        return FormState::open;
    case KeyKind::up:
        row_ = row_ > 0 ? row_ - 1 : 0;
        return FormState::open;
    case KeyKind::down:
    case KeyKind::tab:
        if (row_ + 1 < picks_.size()) {
            ++row_;
        }
        return FormState::open;
    case KeyKind::text:
        if (const auto d = digit(key); d && *d < picks_.size()) {
            row_ = *d;
        }
        return FormState::open;
    case KeyKind::enter:
    case KeyKind::esc:
        return FormState::done;
    case KeyKind::ctrl_c:
    case KeyKind::ctrl_d:
        return FormState::cancelled;
    case KeyKind::backspace:
    case KeyKind::other:
        return FormState::open;
    }
    return FormState::open;
}

std::vector<std::string> PicksForm::render(std::size_t width,
                                           std::optional<std::chrono::seconds> accept_in,
                                           const Style& style) const {
    std::vector<std::string> out;
    auto head =
        std::format(" Before I start — {} pick{}", picks_.size(), picks_.size() == 1 ? "" : "s");
    if (accept_in) {
        head += std::format(" ({} in {} s)",
                            touched_ ? "accepting" : "defaults",
                            std::max<std::int64_t>(accept_in->count(), 0));
    }
    out.push_back(text::truncate(head + ":", width));
    std::size_t q_cols = 0;
    for (const auto& p : picks_) {
        q_cols = std::max(q_cols, text::width(text::sanitize(p.question)));
    }
    q_cols = std::min(q_cols, width / 2);
    for (std::size_t i = 0; i < picks_.size(); ++i) {
        const auto& p = picks_[i];
        const auto num = std::to_string(i + 1);
        const auto lead = " " + (i == row_ ? style.paint(Tone::cyan, num) : num) + "  ";
        const auto question = text::sanitize(p.question);
        std::string line = lead + text::fit(question, q_cols) + "   ";
        for (std::size_t o = 0; o < p.options.size(); ++o) {
            if (o > 0) {
                line += "   ";
            }
            const auto option = text::sanitize(p.options[o]);
            line += o == p.chosen ? style.paint(Tone::bold, "▸ " + option)
                                  : style.paint(Tone::dim, option);
        }
        if (text::width(line) > width) {
            // Too narrow for every option: the chosen one stays visible, the question gives way.
            const auto chosen =
                p.chosen < p.options.size() ? text::sanitize(p.options[p.chosen]) : std::string{};
            const auto fixed = 1 + num.size() + 2 + 3 + 2; // " N  " … "   ▸ "
            const auto room = width > fixed ? width - fixed : 0;
            const auto q = std::min(q_cols, room / 2);
            line = lead + text::fit(question, q) + "   " +
                   style.paint(Tone::bold, "▸ " + text::truncate(chosen, room - q));
        }
        out.push_back(text::width(line) > width ? text::truncate(text::strip_ansi(line), width)
                                                : line);
    }
    out.push_back(style.paint(
        Tone::dim,
        text::truncate(std::format(" ←/→ choose · 1-{} jump · Enter accept all", picks_.size()),
                       width)));
    return out;
}

std::vector<std::string> resume_rows(std::span<const SessionSummary> sessions, std::size_t width) {
    std::vector<std::string> out;
    for (const auto& s : sessions) {
        std::string status = text::sanitize(s.status);
        if (s.total > 0) {
            status += std::format(" · {}/{} done", s.done, s.total);
        }
        if (s.prs_planned > 0) {
            status += std::format(" · PRs {}/{}", s.prs_merged, s.prs_planned);
        }
        if (!s.note.empty()) {
            status += " · " + text::sanitize(s.note);
        }
        if (s.tokens > 0) {
            status += " · " + show::tokens(s.tokens) + " tok";
        }
        auto row = text::fit(show::ago(s.age), 12) + "  " + text::fit(text::sanitize(s.title), 30) +
                   "  " + status;
        out.push_back(text::truncate(row, width > 6 ? width - 6 : width));
    }
    return out;
}

std::vector<std::string> level_options(std::span<const ModelChoice> choices,
                                       std::size_t level,
                                       std::string_view profile,
                                       std::string_view provider) {
    std::vector<std::string> out;
    for (const auto& c : choices) {
        if (level >= 1 && c.profile != profile) {
            continue;
        }
        if (level >= 2 && c.provider != provider) {
            continue;
        }
        const std::array<const std::string*, 3> by_level{&c.profile, &c.provider, &c.model};
        const auto& v = *by_level.at(level);
        if (std::ranges::find(out, v) == out.end()) {
            out.push_back(v);
        }
    }
    return out;
}

namespace {

// Keys read but not used by one picker stay for the next (/model's levels share one key stream:
// `w` Enter `g` Enter typed ahead lands in two pickers, not one).
class PendingKeys final : public KeySource {
public:
    explicit PendingKeys(KeySource& source) : source_(source) {}

    std::expected<std::vector<Key>, Error> read(std::chrono::milliseconds timeout) override {
        if (!held_.empty()) {
            return std::exchange(held_, {});
        }
        return source_.read(timeout);
    }

    void hold(std::span<const Key> rest) { held_.assign(rest.begin(), rest.end()); }

private:
    KeySource& source_;
    std::vector<Key> held_;
};

std::expected<std::size_t, Error>
pick_one(Screen& screen, PendingKeys& keys, Picker& picker, const Style& style) {
    while (true) {
        const auto room = screen.frame_room();
        const auto list_rows = std::clamp<std::size_t>(room > 1 ? room - 1 : 1, 1, kPickerRows);
        screen.set_frame(picker.render(screen.size().cols, list_rows, style));
        if (auto p = screen.paint_now(); !p) {
            return std::unexpected(std::move(p.error()));
        }
        auto got = keys.read(kKeyWait);
        if (!got) {
            return std::unexpected(std::move(got.error()));
        }
        for (std::size_t i = 0; i < got->size(); ++i) {
            switch (picker.key((*got)[i])) {
            case FormState::open:
                break;
            case FormState::done:
                keys.hold(std::span{*got}.subspan(i + 1));
                if (const auto p = picker.picked()) {
                    return *p;
                }
                return std::unexpected(Error{.code = Code::invalid,
                                             .message = "the picker finished without a pick",
                                             .fix = ""});
            case FormState::cancelled:
                return std::unexpected(
                    Error{.code = Code::cancelled, .message = "nothing picked", .fix = ""});
            }
        }
    }
}

} // namespace

std::expected<std::size_t, Error>
run_picker(Screen& screen, KeySource& keys, Picker& picker, const Style& style) {
    PendingKeys pending{keys};
    return pick_one(screen, pending, picker, style);
}

std::expected<ModelChoice, Error> run_model_picker(Screen& screen,
                                                   KeySource& keys,
                                                   std::span<const ModelChoice> all,
                                                   const Style& style) {
    if (all.empty()) {
        return std::unexpected(Error{.code = Code::invalid,
                                     .message = "no models to pick from",
                                     .fix = "lol init (add a provider)"});
    }
    static constexpr std::array<std::string_view, 3> kLevels{"profile", "provider", "model"};
    std::array<std::string, 3> picked;
    PendingKeys pending{keys};
    for (std::size_t level = 0; level < kLevels.size(); ++level) {
        auto options = level_options(all, level, picked[0], picked[1]);
        if (options.size() == 1) {
            picked.at(level) = options.front();
            continue;
        }
        Picker picker{std::format("/model · {}", kLevels.at(level)), options};
        auto i = pick_one(screen, pending, picker, style);
        if (!i) {
            return std::unexpected(std::move(i.error()));
        }
        picked.at(level) = options.at(*i);
    }
    return ModelChoice{.profile = picked[0], .provider = picked[1], .model = picked[2]};
}

std::expected<std::vector<std::size_t>, Error> run_picks(Screen& screen,
                                                         KeySource& keys,
                                                         PicksForm& form,
                                                         const Style& style,
                                                         std::chrono::seconds timeout,
                                                         const Clock& now) {
    const auto chosen = [&] {
        std::vector<std::size_t> out;
        for (const auto& p : form.picks()) {
            out.push_back(p.chosen);
        }
        return out;
    };
    // The wait always ends: `timeout` idle accepts the picks as shown. A key that acts restarts it,
    // so someone choosing is not cut off; a stray key or walking away never holds the run.
    auto deadline = now() + timeout;
    while (true) {
        const auto remaining = deadline - now();
        if (remaining <= std::chrono::steady_clock::duration::zero()) {
            return chosen();
        }
        screen.set_frame(form.render(
            screen.size().cols, std::chrono::ceil<std::chrono::seconds>(remaining), style));
        if (auto p = screen.paint_now(); !p) {
            return std::unexpected(std::move(p.error()));
        }
        auto got = keys.read(kKeyWait);
        if (!got) {
            return std::unexpected(std::move(got.error()));
        }
        if (now() >= deadline) {
            return chosen(); // keys that arrive after the deadline do not reopen it
        }
        for (const auto& k : *got) {
            if (form.acts(k)) {
                deadline = now() + timeout;
            }
            switch (form.key(k)) {
            case FormState::open:
                break;
            case FormState::done:
                return chosen();
            case FormState::cancelled:
                return std::unexpected(Error{
                    .code = Code::cancelled, .message = "the picks were cancelled", .fix = ""});
            }
        }
    }
}

} // namespace lol::ui
