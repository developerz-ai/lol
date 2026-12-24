#include "lol/ui/model_list.hpp"

#include "lol/ui/format.hpp"
#include "lol/ui/sources.hpp"
#include "lol/ui/text.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <iterator>
#include <map>
#include <ranges>
#include <tuple>
#include <utility>

namespace lol::ui {

namespace {

// While nothing is typed, a block of more than kMany models shows about kBest of them, and of a
// family no more than kOfFamily when other families want the room.
constexpr std::size_t kMany = 16;
constexpr std::size_t kBest = 12;
constexpr std::size_t kOfFamily = 3;

constexpr std::size_t kLead = 5; // ` ▸ ✓ `
constexpr std::size_t kGap = 3;
constexpr std::size_t kFamilyMax = 10;
constexpr std::size_t kIdMin = 24; // a column gives way before an id is cut below this

constexpr std::string_view kContext = "context";
constexpr std::string_view kPrice = "$ in / out per M";
constexpr std::string_view kIntel = "intel";
constexpr std::string_view kCredit = "intel: Epoch AI, CC BY 4.0"; // its licence asks for it

constexpr double kCheap = 1; // USD per million input tokens

bool is_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

char lower(char c) noexcept {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

// Everything in ASCII but letters and digits.
bool separates(char c) noexcept {
    return static_cast<unsigned char>(c) < 0x80 && !is_digit(c) &&
           !(lower(c) >= 'a' && lower(c) <= 'z');
}

std::string_view bare_name(std::string_view id) noexcept {
    return id.substr(id.rfind('/') + 1); // all of it without a slash
}

// Whether `word` with one slip mended starts `name`: two letters swapped or, from four letters on,
// one that is wrong, missing or too many. A digit is no slip: another version is another model.
bool slipped(std::string_view word, std::string_view name) noexcept {
    const auto at = static_cast<std::size_t>(std::ranges::mismatch(word, name).in1 - word.begin());
    if (at == word.size() || is_digit(word[at])) {
        return false;
    }
    const auto goes_on = [&](std::size_t in_word, std::size_t in_name) {
        return in_name <= name.size() && name.substr(in_name).starts_with(word.substr(in_word));
    };
    if (word.size() >= 3 && at + 1 < word.size() && at + 1 < name.size() &&
        word[at] == name[at + 1] && word[at + 1] == name[at] && !is_digit(name[at]) &&
        goes_on(at + 2, at + 2)) {
        return true;
    }
    if (word.size() < 4) {
        return false;
    }
    const bool letter_there = at < name.size() && !is_digit(name[at]);
    return goes_on(at + 1, at) ||
           (letter_there && (goes_on(at + 1, at + 1) || goes_on(at, at + 1)));
}

bool scattered(std::string_view word, std::string_view name) noexcept {
    for (const char c : name) {
        if (!word.empty() && word.front() == c) {
            word.remove_prefix(1);
        }
    }
    return word.empty();
}

std::string price_text(const ModelChoice& m) {
    const auto one = [](const std::optional<double>& usd) {
        return usd ? show::price(*usd) : std::string{"?"};
    };
    const bool known = m.price_in || m.price_out;
    if (m.billing == "free" || (known && m.price_in.value_or(0) + m.price_out.value_or(0) <= 0 &&
                                m.billing != "subscription")) {
        return "free";
    }
    auto price = known ? one(m.price_in) + " / " + one(m.price_out) : std::string{};
    if (m.billing != "subscription") {
        return price;
    }
    // What the tokens would cost elsewhere: in brackets, so nobody reads it as the bill.
    return known ? "sub (" + price + ")" : "sub";
}

void clean(std::optional<double>& number) {
    if (number && (!std::isfinite(*number) || *number < 0)) {
        number.reset();
    }
}

} // namespace

// How well a word matches a model, the worst first.
enum class ModelList::Fit : std::uint8_t {
    none,
    scattered, // its letters stand in the id in this order
    slip,      // it starts a part, but for one slip
    inside,    // of a part
    tag,       // it filters
    start,     // of a part
};

struct ModelList::Word {
    std::string text;
    bool filters = false; // `sub`, `api`, `free`, `cheap`, or the start of one
};

std::vector<int> model_version(std::string_view model_id) {
    const auto id = bare_name(model_id);
    std::vector<int> out;
    bool date = false;
    for (std::size_t at = 0; at < id.size();) {
        const auto from = id.find_first_of("0123456789", at);
        if (from == std::string_view::npos) {
            break;
        }
        const auto to = std::min(id.find_first_not_of("0123456789", from), id.size());
        const bool size = to < id.size() && std::string_view{"bkm"}.contains(lower(id[to]));
        date = to - from == 4 || (date && to - from == 2 && from == at + 1); // `2026-10-16`
        if (to - from < 3 && !size && !date) {
            int n = 0;
            std::from_chars(id.data() + from, id.data() + to, n); // at most two digits: it parses
            out.push_back(n);
        }
        at = to;
    }
    return out;
}

ModelList::Spelled ModelList::spell(std::string_view name) {
    Spelled out;
    char before = ' ';
    for (const char c : name) {
        if (!separates(c)) {
            const bool number = is_digit(c);
            out.text += lower(c);
            out.at.push_back(separates(before) || (number && !is_digit(before)) ? Spelled::At::start
                             : number ? Spelled::At::number
                                      : Spelled::At::inside);
        }
        before = c;
    }
    return out;
}

ModelList::Entry ModelList::entry_of(const ModelChoice& model) {
    auto m = model;
    clean(m.price_in);
    clean(m.price_out);
    clean(m.intel);
    Entry out{
        .id = show::one_line(m.model),
        .family = show::one_line(m.family),
        .context = m.context > 0 ? show::tokens(m.context) : std::string{},
        .price = price_text(m),
        .intel = m.intel ? std::format("{:.0f}", *m.intel) : std::string{},
        .score = m.intel,
        .version = model_version(m.model),
        .names = {spell(m.model), spell(m.family), spell(m.source)},
        .tags = {spell(billing_word(m.billing)).text},
        .bare = spell(bare_name(m.model)).text,
        .current = m.current,
    };
    if (m.billing == "free" || (m.price_in && *m.price_in < kCheap)) {
        out.tags.emplace_back("cheap");
    }
    return out;
}

ModelList::ModelList(std::span<const ModelChoice> models, std::span<const Source> sources) {
    entries_.reserve(models.size());
    // Whose, by what is paid first: subscriptions, API, free.
    std::map<std::tuple<int, std::string_view, std::string_view>, std::vector<std::size_t>> blocks;
    for (std::size_t i = 0; i < models.size(); ++i) {
        const auto& m = models[i];
        entries_.push_back(entry_of(m));
        blocks[{billing_rank(m.billing), m.billing, m.source}].push_back(i);
    }
    for (const auto& [key, members] : blocks) {
        const auto& [rank, billing, id] = key;
        const auto& provider = models[members.front()].provider;
        Block block{.name = show::one_line(billing_word(billing)), .size = members.size()};
        if (!id.empty()) {
            block.name += (block.name.empty() ? "" : " · ") + show::one_line(id);
        }
        if (block.name.empty()) {
            block.name = "other";
        }
        // Its state once: `$3.10 today` over what is free would be wrong.
        const auto same = [&](const Source& s) {
            return s.provider == provider && s.id == id &&
                   (s.billing == billing ||
                    !blocks.contains({billing_rank(s.billing), s.billing, id}));
        };
        if (const auto s = std::ranges::find_if(sources, same); s != sources.end()) {
            block.state = show::one_line(s->state);
        }
        blocks_.push_back(std::move(block));
        add_block(members);
    }
}

bool ModelList::newer(std::size_t a, std::size_t b) const {
    const auto& left = entries_[a];
    const auto& right = entries_[b];
    if (left.version != right.version) {
        return left.version > right.version;
    }
    // The plain name before its variants, and of two dates the later.
    return left.id.size() != right.id.size() ? left.id.size() < right.id.size()
                                             : left.id > right.id;
}

// Newest first; those with a score share their places among them by it. (Comparing two by score
// when both have one and by version else is no order: it can go round in a circle.)
void ModelList::sort_family(std::vector<std::size_t>& family) const {
    std::ranges::stable_sort(family, [this](auto a, auto b) { return newer(a, b); });
    std::vector<std::size_t> scored;
    std::ranges::copy_if(family, std::back_inserter(scored), [this](auto i) {
        return entries_[i].score.has_value();
    });
    std::ranges::stable_sort(
        scored, std::ranges::greater{}, [this](auto i) { return entries_[i].score.value_or(0); });
    auto next = scored.begin();
    for (auto& i : family) {
        if (entries_[i].score) {
            i = *next++;
        }
    }
}

void ModelList::add_block(std::span<const std::size_t> members) {
    struct Family {
        std::string_view name;
        std::vector<std::size_t> models;
        double best = -1; // without a score after those with one, as the provider lists them
    };

    std::vector<Family> families;
    for (const auto i : members) {
        const auto& e = entries_[i];
        auto at = std::ranges::find(families, std::string_view{e.family}, &Family::name);
        if (at == families.end()) {
            at = families.insert(at, Family{.name = e.family, .models = {}});
        }
        at->models.push_back(i);
        at->best = std::max(at->best, e.score.value_or(-1));
    }
    std::ranges::stable_sort(families, std::ranges::greater{}, &Family::best);

    struct Candidate {
        std::size_t model;
        std::size_t family;
        std::size_t nth; // of its family
    };

    std::vector<Candidate> all;
    for (std::size_t f = 0; f < families.size(); ++f) {
        sort_family(families[f].models);
        for (std::size_t n = 0; n < families[f].models.size(); ++n) {
            all.push_back({.model = families[f].models[n], .family = f, .nth = n});
        }
    }
    for (const auto& c : all) {
        entries_[c.model].block = blocks_.size() - 1;
        entries_[c.model].place = placed_++;
    }
    if (all.size() <= kMany) {
        std::ranges::transform(all, std::back_inserter(best_), &Candidate::model);
        return;
    }
    // The best of them: by score, and where nobody scored them the first of each family.
    std::ranges::stable_sort(all, [this](const Candidate& a, const Candidate& b) {
        return std::pair{-entries_[a.model].score.value_or(-1), a.nth} <
               std::pair{-entries_[b.model].score.value_or(-1), b.nth};
    });
    const auto of_family = std::max(kOfFamily, kBest / families.size());
    std::vector<std::size_t> taken(families.size());
    std::vector<std::size_t> shown;
    for (const auto& c : all) {
        const bool room = shown.size() < kBest && taken[c.family] < of_family;
        if (room || entries_[c.model].current) {
            shown.push_back(c.model);
            ++taken[c.family];
        }
    }
    std::ranges::sort(shown, {}, [this](auto i) { return entries_[i].place; });
    std::ranges::copy(shown, std::back_inserter(best_));
}

std::vector<ModelList::Word> ModelList::words_of(std::string_view query) {
    constexpr std::array<std::string_view, 4> kFilters{"subscription", "api", "free", "cheap"};
    std::vector<Word> out;
    for (const auto part : std::views::split(query, ' ')) {
        Word word{.text = spell(std::string_view{part}).text};
        word.filters = word.text.size() >= 3 && std::ranges::any_of(kFilters, [&](auto filter) {
                           return filter.starts_with(word.text);
                       });
        if (!word.text.empty()) {
            out.push_back(std::move(word));
        }
    }
    return out;
}

ModelList::Fit ModelList::fit(const Word& word, const Entry& entry, Fit least) {
    auto best = Fit::none;
    for (const auto& name : entry.names) {
        for (auto at = name.text.find(word.text); at != std::string::npos;
             at = name.text.find(word.text, at + 1)) {
            const auto end = at + word.text.size();
            // `gpt5` is no start of `gpt-55`.
            const bool cuts = end < name.at.size() && name.at[end] == Spelled::At::number;
            const bool starts = name.at[at] == Spelled::At::start && !cuts;
            best = std::max(best, starts ? Fit::start : Fit::inside);
        }
    }
    const bool tagged =
        std::ranges::any_of(entry.tags, [&](const auto& t) { return t.starts_with(word.text); });
    if (word.filters) {
        return best == Fit::start ? best : tagged ? Fit::tag : Fit::none;
    }
    best = std::max(best, tagged ? Fit::tag : Fit::none);
    if (best != Fit::none || least > Fit::slip) {
        return best;
    }
    const auto starts_with_slip = [&](const Spelled& name) {
        for (std::size_t i = 0; i < name.text.size(); ++i) {
            if (name.at[i] == Spelled::At::start &&
                slipped(word.text, std::string_view{name.text}.substr(i))) {
                return true;
            }
        }
        return false;
    };
    if (std::ranges::any_of(entry.names, starts_with_slip) ||
        std::ranges::any_of(entry.tags, [&](const auto& t) { return slipped(word.text, t); })) {
        return Fit::slip;
    }
    return least <= Fit::scattered && scattered(word.text, entry.names.front().text)
               ? Fit::scattered
               : Fit::none;
}

// Every model that all words match at least that well, the best match first.
std::vector<std::size_t> ModelList::matches(std::span<const Word> words, Fit least) const {
    std::string whole; // all that names a model, to know its full name by
    for (const auto& w : words) {
        whole += w.filters ? "" : w.text;
    }

    struct Hit {
        int fit;
        std::size_t model;
    };

    std::vector<Hit> hits;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const auto& e = entries_[i];
        int sum = whole == e.bare || whole == e.names.front().text ? 1 : 0;
        const bool all = std::ranges::all_of(words, [&](const Word& w) {
            const auto f = fit(w, e, least);
            sum += std::to_underlying(f);
            return f != Fit::none && f >= least;
        });
        if (all) {
            hits.push_back({.fit = sum, .model = i});
        }
    }
    std::ranges::sort(hits, [this](const Hit& a, const Hit& b) {
        const auto key = [this](const Hit& h) {
            return std::pair{-h.fit, -entries_[h.model].score.value_or(-1)};
        };
        const auto& left = entries_[a.model];
        const auto& right = entries_[b.model];
        return key(a) != key(b)                ? key(a) < key(b)
               : left.version != right.version ? left.version > right.version
                                               : left.place < right.place;
    });
    std::vector<std::size_t> out(hits.size());
    std::ranges::transform(hits, out.begin(), &Hit::model);
    return out;
}

ModelList::Found ModelList::find(std::string_view query) const {
    const auto words = words_of(query);
    if (words.empty()) {
        const auto now =
            std::ranges::find_if(best_, [this](auto i) { return entries_[i].current; });
        return {.rows = best_,
                .marked = now == best_.end() ? 0 : static_cast<std::size_t>(now - best_.begin()),
                .searched = false};
    }
    std::vector<std::size_t> hits;
    // Letters all over an id match much: only when no slip explains the word.
    for (const auto least : {Fit::inside, Fit::slip, Fit::scattered}) {
        hits = matches(words, least);
        if (!hits.empty()) {
            break;
        }
    }
    // The best match first, and with it its family, then the rest of its block.
    std::map<std::size_t, std::size_t> block;
    std::map<std::pair<std::size_t, std::string_view>, std::size_t> family;
    using Key = std::tuple<std::size_t, std::size_t, std::size_t>;
    std::vector<std::pair<Key, std::size_t>> order;
    for (std::size_t n = 0; n < hits.size(); ++n) {
        const auto& e = entries_[hits[n]];
        const auto of_block = block.try_emplace(e.block, n).first->second;
        const auto of_family = family.try_emplace({e.block, e.family}, n).first->second;
        order.push_back({{of_block, of_family, n}, hits[n]});
    }
    std::ranges::sort(order);
    std::ranges::transform(order, hits.begin(), &std::pair<Key, std::size_t>::second);
    return {.rows = std::move(hits), .marked = 0, .searched = true};
}

ModelList::Columns ModelList::columns(std::span<const std::size_t> rows, std::size_t width) const {
    Columns cols;
    for (const auto i : rows) {
        const auto& e = entries_[i];
        cols.family = std::max(cols.family, std::min(text::width(e.family), kFamilyMax));
        cols.id = std::max(cols.id, text::width(e.id));
        cols.context = std::max(cols.context, text::width(e.context));
        cols.price = std::max(cols.price, text::width(e.price));
        cols.intel = std::max(cols.intel, text::width(e.intel));
    }
    const auto at_least = [](std::size_t& col, std::string_view label) {
        col = col == 0 ? 0 : std::max(col, label.size());
    };
    at_least(cols.context, kContext);
    at_least(cols.price, kPrice);
    at_least(cols.intel, kIntel);
    const auto beside_id = [&cols] {
        std::size_t sum = kLead;
        for (const auto col : {cols.family, cols.context, cols.price, cols.intel}) {
            sum += col == 0 ? 0 : col + kGap;
        }
        return sum;
    };
    for (auto* col : {&cols.intel, &cols.price, &cols.context, &cols.family}) {
        if (beside_id() + std::min(cols.id, kIdMin) > width) {
            *col = 0;
        }
    }
    cols.id = std::min(cols.id, width > beside_id() ? width - beside_id() : 1);
    return cols;
}

namespace {

// A row of cells: each starts at its column, and nothing blank ends the row.
class Cells {
public:
    Cells(std::string lead, const Style& style) : line_(std::move(lead)), style_(style) {}

    void add(std::size_t cols, std::string_view text, bool right, std::optional<Tone> tone) {
        if (cols == 0) {
            return;
        }
        const auto cut = text::truncate(text, cols);
        const auto blank = cols - text::width(cut);
        if (cut.empty()) {
            blanks_ += cols;
        } else {
            line_.append(blanks_ + (right ? blank : 0), ' ');
            line_ += tone ? style_.paint(*tone, cut) : cut;
            blanks_ = right ? 0 : blank;
        }
        blanks_ += kGap;
    }

    [[nodiscard]] std::string line() && { return std::move(line_); }

private:
    std::string line_;
    const Style& style_;
    std::size_t blanks_ = 0; // still to write, if a cell follows
};

} // namespace

std::string ModelList::row(
    const Entry& entry, const Columns& cols, bool names_family, bool marked, const Style& style) {
    Cells cells{" " + (marked ? style.paint(Tone::cyan, "▸") : " ") + " " +
                    (entry.current ? style.paint(Tone::green, "✓") : " ") + " ",
                style};
    cells.add(cols.family, names_family ? entry.family : "", false, Tone::dim);
    cells.add(cols.id,
              text::truncate_path(entry.id, cols.id),
              false,
              marked ? std::optional{Tone::bold} : std::nullopt);
    cells.add(cols.context, entry.context, true, Tone::dim);
    cells.add(cols.price, entry.price, false, Tone::dim);
    cells.add(cols.intel, entry.intel, true, Tone::dim);
    return std::move(cells).line();
}

std::vector<std::string> ModelList::render(std::string head,
                                           const Found& found,
                                           std::size_t width,
                                           std::size_t max_rows,
                                           const Style& style) const {
    struct Line {
        enum class Kind : std::uint8_t { heading, model, more } kind;
        std::size_t block;
        std::size_t n = 0; // which of found.rows, or how many more
    };

    std::vector<Line> lines;
    std::size_t marked = 0; // its line
    std::size_t shown = 0;  // of the block
    const auto block_of = [&](std::size_t n) { return entries_[found.rows[n]].block; };
    for (std::size_t n = 0; n < found.rows.size(); ++n) {
        const auto block = block_of(n);
        if (n == 0 || block != block_of(n - 1)) {
            lines.push_back({.kind = Line::Kind::heading, .block = block});
            shown = 0;
        }
        if (n == found.marked) {
            marked = lines.size();
        }
        lines.push_back({.kind = Line::Kind::model, .block = block, .n = n});
        ++shown;
        const bool ends = n + 1 == found.rows.size() || block != block_of(n + 1);
        if (ends && !found.searched && shown < blocks_[block].size) {
            lines.push_back(
                {.kind = Line::Kind::more, .block = block, .n = blocks_[block].size - shown});
        }
    }

    const auto cols = columns(found.rows, width);
    if (cols.intel > 0 && text::width(head) + kGap + kCredit.size() <= width) {
        head.append(width - text::width(head) - kCredit.size(), ' ');
        head += style.paint(Tone::dim, kCredit);
    }
    std::vector<std::string> out{std::move(head)};
    auto room = std::max<std::size_t>(max_rows, 1);
    if (room > 5 && cols.context + cols.price + cols.intel > 0) {
        --room;
        Cells labels{std::string(kLead, ' '), style};
        labels.add(cols.family, "", false, Tone::dim);
        labels.add(cols.id, "model", false, Tone::dim);
        labels.add(cols.context, kContext, true, Tone::dim);
        labels.add(cols.price, kPrice, false, Tone::dim);
        labels.add(cols.intel, kIntel, true, Tone::dim);
        out.push_back(std::move(labels).line());
    }

    // The lines in view: down to the marked one, or to the `+N more` right under it.
    const auto in_view = [&](std::size_t most) {
        const bool more_below =
            most > 2 && marked + 1 < lines.size() && lines[marked + 1].kind == Line::Kind::more;
        const auto until = marked + (more_below ? 2 : 1);
        auto next = until > most ? until - most : 0;
        std::vector<Line> view;
        if (most > 1 && lines[next].kind != Line::Kind::heading) {
            ++next; // for the heading of what is in view, unless another block starts right here
            if (lines[next].kind != Line::Kind::heading) {
                view.push_back({.kind = Line::Kind::heading, .block = lines[next].block});
            }
        }
        for (; next < lines.size() && view.size() < most; ++next) {
            view.push_back(lines[next]);
        }
        return std::pair{std::move(view), std::span{lines}.subspan(next)};
    };
    auto [view, below] = in_view(room);
    if (!below.empty() && room > 2) {
        std::tie(view, below) = in_view(room - 1); // the last row names what is cut off
    }

    const Entry* above = nullptr; // the row over this one
    for (const auto& line : view) {
        const auto& block = blocks_[line.block];
        switch (line.kind) {
        case Line::Kind::heading: {
            auto text = "   " + style.paint(Tone::bold,
                                            text::truncate(block.name, width > 3 ? width - 3 : 1));
            const auto used = 3 + text::width(block.name) + 3;
            if (const auto state = show::whole_facts(block.state, width > used ? width - used : 0);
                !state.empty()) {
                text += style.paint(Tone::dim, " · " + state);
            }
            out.push_back(std::move(text));
            above = nullptr;
            break;
        }
        case Line::Kind::model: {
            const auto& e = entries_[found.rows[line.n]];
            const bool names_family = above == nullptr || above->family != e.family;
            out.push_back(row(e, cols, names_family, line.n == found.marked, style));
            above = &e;
            break;
        }
        case Line::Kind::more:
            out.push_back(
                style.paint(Tone::dim,
                            text::truncate(std::string(kLead, ' ') +
                                               std::format("+{} more: type to search", line.n),
                                           width)));
            break;
        }
    }
    if (!below.empty() && room > 2) {
        const auto models = std::ranges::count(below, Line::Kind::model, &Line::kind);
        std::string names;
        const auto name = [&](std::size_t block) {
            names += (names.empty() ? "" : ", ") + blocks_[block].name;
        };
        for (const auto& line : below) {
            if (line.kind == Line::Kind::heading) {
                name(line.block);
            }
        }
        if (below.front().kind != Line::Kind::heading) {
            name(below.front().block); // the one in view goes on
        }
        out.push_back(style.paint(
            Tone::dim, text::truncate(std::format("   ↓ {} more: {}", models, names), width)));
    }
    return out;
}

} // namespace lol::ui
