#include "lol/ui/picker.hpp"

#include "lol/ui/format.hpp"
#include "lol/ui/text.hpp"

#include <climits>

#include <algorithm>
#include <format>
#include <iterator>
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

// The most rows a list of models takes: some of what stands above stays, beside its title and rule.
std::size_t rows_for_models(std::size_t screen_rows) noexcept {
    constexpr std::size_t kLeft = 6;
    return screen_rows > kPickerRows + kLeft ? screen_rows - kLeft : kPickerRows;
}

std::string
title_row(std::string_view title, std::string_view query, std::size_t width, const Style& style) {
    constexpr std::size_t kBetween = 5; // the blanks and the mark in ` title  ❯ typed`
    constexpr std::size_t kTyped = 16;  // columns a long title leaves to what is typed
    const auto room = width > kBetween ? width - kBetween : 1;
    const auto name = text::truncate(show::one_line(title), room - std::min(kTyped, room / 2));
    return " " + style.paint(Tone::bold, name) + "  " + style.paint(Tone::green, "❯") + " " +
           text::truncate(text::sanitize(query), room - text::width(name));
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

Picker::Picker(std::string title, ModelList models)
    : title_(std::move(title)), models_(std::move(models)) {
    refilter();
}

void Picker::refilter() {
    found_ = models_ ? models_->find(query_)
                     : ModelList::Found{.rows = fuzzy_filter(query_, items_, items_.size())};
}

std::size_t Picker::most_rows(std::size_t screen_rows) const noexcept {
    return models_ ? rows_for_models(screen_rows) : kPickerRows;
}

FormState Picker::key(const Key& key) {
    switch (key.kind) {
    case KeyKind::text:
        if (const auto d = digit(key); numbered_ && query_.empty() && d && *d < items_.size()) {
            picked_ = d;
            return FormState::done;
        }
        [[fallthrough]];
    case KeyKind::pasted:
        append_utf8(query_, key.ch);
        refilter();
        return FormState::open;
    case KeyKind::backspace:
        pop_utf8(query_);
        refilter();
        return FormState::open;
    case KeyKind::up:
        found_.marked -= found_.marked > 0 ? 1UZ : 0UZ;
        return FormState::open;
    case KeyKind::down:
    case KeyKind::tab:
        if (found_.marked + 1 < found_.rows.size()) {
            ++found_.marked;
        }
        return FormState::open;
    case KeyKind::enter:
        if (found_.rows.empty()) {
            return FormState::open;
        }
        picked_ = found_.rows[found_.marked];
        return FormState::done;
    case KeyKind::esc:
    case KeyKind::ctrl_c:
    case KeyKind::ctrl_d:
        return FormState::cancelled;
    case KeyKind::left:
    case KeyKind::right:
    case KeyKind::cursor:
    case KeyKind::other:
        return FormState::open;
    }
    return FormState::open;
}

std::vector<std::string>
Picker::render(std::size_t width, std::size_t max_rows, const Style& style) const {
    std::vector<std::string> out;
    out.push_back(title_row(title_, query_, width, style));
    if (models_ && !found_.rows.empty()) {
        return models_->render(std::move(out.front()), found_, width, max_rows, style);
    }
    if (found_.rows.empty()) {
        out.push_back(style.paint(Tone::dim, "   no match"));
        return out;
    }
    const auto rows = std::max<std::size_t>(max_rows, 1);
    const auto first = found_.marked >= rows ? found_.marked - rows + 1 : 0;
    const auto last = std::min(found_.rows.size(), first + rows);
    for (auto i = first; i < last; ++i) {
        const auto idx = found_.rows[i];
        const auto num = numbered_ ? std::format("{}  ", idx + 1) : std::string{};
        const auto room = width > 4 + num.size() ? width - 4 - num.size() : 1;
        const auto body = text::truncate(text::sanitize(items_[idx]), room);
        if (i == found_.marked) {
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

std::vector<std::string> resume_rows(std::span<const SessionSummary> sessions, std::size_t width) {
    std::vector<std::string> out;
    for (const auto& s : sessions) {
        std::string status = text::sanitize(s.status);
        if (s.tokens > 0) {
            status += " · " + show::tokens(s.tokens) + " tok";
        }
        auto row = text::fit(show::ago(s.age), 12) + "  " + text::fit(text::sanitize(s.title), 30) +
                   "  " + status;
        out.push_back(text::truncate(row, width > 6 ? width - 6 : width));
    }
    return out;
}

namespace {

// Why a source that was opened has nothing to pick, and what to do.
std::vector<std::string> no_models(const SourceList::Row& source) {
    if (source.cut_off) {
        return {source.state, source.fix.empty() ? std::string{} : "fix: " + source.fix};
    }
    if (source.idle || source.state.empty()) {
        return {"no models now · " + source.state};
    }
    return {std::format("it lists none · one you know by name: /model {}/<model>",
                        show::one_line(source.provider))};
}

} // namespace

ModelPicker::ModelPicker(std::vector<ModelChoice> models, std::vector<Source> sources)
    : models_(std::move(models))
    , states_(std::move(sources))
    , sources_(models_, states_)
    , marked_(sources_.current()) {
    if (sources_.rows().size() == 1) {
        open_marked();
    }
}

std::size_t ModelPicker::most_rows(std::size_t screen_rows) const noexcept {
    return rows_for_models(screen_rows);
}

void ModelPicker::open_marked() {
    const auto& source = sources_.rows()[marked_];
    std::vector<ModelChoice> served;
    std::ranges::transform(
        source.models, std::back_inserter(served), [this](std::size_t i) { return models_[i]; });
    const auto profile = sources_.one_profile() ? std::string{} : " · " + source.profile;
    open_.emplace(std::format("/model{} · {}", profile, source.name), ModelList{served, states_});
    searches_ = false;
}

FormState ModelPicker::key(const Key& key) {
    if (open_) {
        return key_in(*open_, key);
    }
    const auto count = sources_.rows().size();
    switch (key.kind) {
    case KeyKind::text:
    case KeyKind::pasted:
        searches_ = true;
        return key_in(open_.emplace("/model", ModelList{models_, states_}), key);
    case KeyKind::up:
        marked_ -= marked_ > 0 ? 1UZ : 0UZ;
        return FormState::open;
    case KeyKind::down:
    case KeyKind::tab:
        marked_ += marked_ + 1 < count ? 1UZ : 0UZ;
        return FormState::open;
    case KeyKind::enter:
        if (count > 0) {
            open_marked();
        }
        return FormState::open;
    case KeyKind::esc:
    case KeyKind::ctrl_c:
    case KeyKind::ctrl_d:
        return FormState::cancelled;
    case KeyKind::backspace:
    case KeyKind::left:
    case KeyKind::right:
    case KeyKind::cursor:
    case KeyKind::other:
        return FormState::open;
    }
    return FormState::open;
}

FormState ModelPicker::key_in(Picker& models, const Key& key) {
    if (key.kind == KeyKind::esc && !searches_ && sources_.rows().size() > 1) {
        open_.reset();
        return FormState::open;
    }
    const auto state = models.key(key);
    if (state == FormState::done) {
        const auto i = models.picked().value_or(0);
        picked_ = searches_ ? i : sources_.rows()[marked_].models[i];
    } else if (searches_ && models.query().empty()) {
        open_.reset();
    }
    return state;
}

std::vector<std::string>
ModelPicker::render(std::size_t width, std::size_t max_rows, const Style& style) const {
    if (open_) {
        auto rows = open_->render(width, max_rows, style);
        if (!searches_ && sources_.rows()[marked_].models.empty()) {
            rows.resize(1); // the title
            for (const auto& said : no_models(sources_.rows()[marked_])) {
                for (const auto& row : text::wrap(said, width > 3 ? width - 3 : 1)) {
                    rows.push_back(style.paint(Tone::dim, "   " + row));
                }
            }
            rows.resize(std::min(rows.size(), max_rows + 1));
        }
        return rows;
    }
    auto head = title_row("/model", "", width, style);
    const auto hint = std::format("Enter: its models · type: search all {}", models_.size());
    if (const auto used = text::width(head); used + 2 + text::width(hint) <= width) {
        head.append(width - used - text::width(hint), ' ');
        head += style.paint(Tone::dim, hint);
    }
    return sources_.render(std::move(head), marked_, width, max_rows, style);
}

namespace {

// `form`: a Picker or a ModelPicker.
template <class Form>
std::expected<std::size_t, Error>
run_form(Screen& screen, KeySource& keys, Form& form, const Style& style) {
    while (true) {
        const auto room = screen.frame_room();
        const auto size = screen.size();
        const auto list_rows =
            std::clamp<std::size_t>(room > 1 ? room - 1 : 1, 1, form.most_rows(size.rows));
        screen.set_frame(form.render(size.cols, list_rows, style));
        if (auto p = screen.paint_now(); !p) {
            return std::unexpected(std::move(p.error()));
        }
        const auto got = keys.read(kKeyWait);
        if (!got) {
            return std::unexpected(got.error());
        }
        for (const auto& key : *got) {
            if (key.kind == KeyKind::cursor) {
                screen.cursor_at(key.ch);
                continue;
            }
            switch (form.key(key)) {
            case FormState::open:
                break;
            case FormState::done:
                if (const auto p = form.picked()) {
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
    return run_form(screen, keys, picker, style);
}

std::expected<ModelChoice, Error> run_model_picker(Screen& screen,
                                                   KeySource& keys,
                                                   std::span<const ModelChoice> all,
                                                   std::span<const Source> sources,
                                                   const Style& style) {
    ModelPicker picker{{all.begin(), all.end()}, {sources.begin(), sources.end()}};
    if (picker.empty()) {
        return std::unexpected(Error{.code = Code::invalid,
                                     .message = "no models to pick from",
                                     .fix = "lol init (add a provider)"});
    }
    return run_form(screen, keys, picker, style).transform([&](std::size_t i) { return all[i]; });
}

} // namespace lol::ui
