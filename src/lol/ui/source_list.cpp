#include "lol/ui/source_list.hpp"

#include "lol/ui/format.hpp"
#include "lol/ui/list_view.hpp"
#include "lol/ui/sources.hpp"
#include "lol/ui/text.hpp"

#include <algorithm>
#include <format>
#include <map>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>

namespace lol::ui {

namespace {

constexpr std::size_t kLead = 5; // ` ▸ ✓ `
constexpr std::size_t kGap = 3;
constexpr std::size_t kNameMax = 28;
constexpr std::size_t kProfileMax = 16;
constexpr std::size_t kStateMin = 12; // `2 of 2 ready`

std::string lower(std::string_view s) {
    std::string out{s};
    std::ranges::transform(out, out.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    });
    return out;
}

// The groups in their order, and what each is called.
std::pair<int, std::string> group_of(const SourceList::Row& row) {
    if (row.cut_off) {
        return {5, "not connected"};
    }
    return row.billing.empty()
               ? std::pair{4, std::string{"other"}}
               : std::pair{billing_rank(row.billing), show::one_line(billing_title(row.billing))};
}

// The facts that fit whole, and of the next one what it says without its reset:
// `2 of 2 ready · week 53% used`.
std::string in_cols(std::string_view state, std::size_t cols) {
    constexpr std::string_view kNext = " · ";
    auto out = show::whole_facts(state, cols);
    if (out.size() == state.size()) {
        return out;
    }
    auto next = state.substr(out.empty() ? 0 : out.size() + kNext.size());
    next = next.substr(0, next.find(kNext));
    const auto reset = next.find(", resets ");
    if (reset == std::string_view::npos) {
        return out;
    }
    const auto more =
        (out.empty() ? "" : out + std::string{kNext}) + std::string{next.substr(0, reset)};
    return text::width(more) <= cols ? more : out;
}

// What most of the models are; of as many, what is paid first.
std::string most_billed(std::span<const ModelChoice> models, std::span<const std::size_t> which) {
    std::map<std::pair<int, std::string_view>, int> count;
    for (const auto i : which) {
        if (!models[i].billing.empty()) {
            ++count[{billing_rank(models[i].billing), models[i].billing}];
        }
    }
    const auto most =
        std::ranges::max_element(count, {}, [](const auto& entry) { return entry.second; });
    return most == count.end() ? std::string{} : std::string{most->first.second};
}

} // namespace

SourceList::SourceList(std::span<const ModelChoice> models, std::span<const Source> sources) {
    std::vector<std::string_view> profiles; // as they come
    const auto row_of = [&](const auto& of, std::string_view id) -> Row& {
        if (std::ranges::find(profiles, of.profile) == profiles.end()) {
            profiles.emplace_back(of.profile);
        }
        const auto at = std::ranges::find_if(
            rows_, [&](const Row& r) { return r.provider == of.provider && r.id == id; });
        return at != rows_.end()
                   ? *at
                   : rows_.emplace_back(Row{.profile = of.profile,
                                            .provider = of.provider,
                                            .id = std::string{id},
                                            .name = of.name.empty() ? std::string{id} : of.name});
    };
    for (std::size_t i = 0; i < models.size(); ++i) {
        auto& row = row_of(models[i], models[i].source);
        row.models.push_back(i);
        row.current = row.current || models[i].current;
    }
    for (const auto& s : sources) {
        auto& row = row_of(s, s.id);
        row.billing = s.billing;
        row.state = show::one_line(s.state);
        row.idle = s.idle;
        row.cut_off = s.cut_off;
        row.fix = show::one_line(s.fix);
    }
    std::erase_if(rows_, [](const Row& r) { return r.models.empty() && r.state.empty(); });
    for (auto& row : rows_) {
        if (auto billing = most_billed(models, row.models); !billing.empty()) {
            row.billing = std::move(billing);
        }
        row.name = show::one_line(row.name);
    }
    std::ranges::stable_sort(rows_, {}, [&profiles](const Row& r) {
        return std::tuple{group_of(r),
                          r.idle,
                          std::ranges::find(profiles, r.profile) - profiles.begin(),
                          lower(r.name)};
    });
    one_profile_ =
        std::ranges::all_of(rows_, [this](const Row& r) { return r.profile == rows_[0].profile; });
}

std::size_t SourceList::current() const noexcept {
    const auto at = std::ranges::find(rows_, true, &Row::current);
    return at == rows_.end() ? 0 : static_cast<std::size_t>(at - rows_.begin());
}

std::vector<std::string> SourceList::render(std::string head,
                                            std::size_t marked,
                                            std::size_t width,
                                            std::size_t max_rows,
                                            const Style& style) const {
    using Kind = ListLine::Kind;
    std::vector<ListLine> lines;
    std::size_t at = 0; // the marked one's line
    for (std::size_t n = 0; n < rows_.size(); ++n) {
        if (n == 0 || group_of(rows_[n]) != group_of(rows_[n - 1])) {
            lines.push_back({.kind = Kind::heading, .group = n}); // named by its first row
        }
        if (n == marked) {
            at = lines.size();
        }
        lines.push_back(
            {.kind = Kind::row, .group = lines.empty() ? 0 : lines.back().group, .n = n});
    }

    // The name stays, and whose it is as long as that leaves room to say how it stands.
    std::size_t name_cols = 0;
    std::size_t profile_cols = 0;
    for (const auto& row : rows_) {
        name_cols = std::max(name_cols, std::min(text::width(row.name), kNameMax));
        profile_cols =
            std::max(profile_cols, std::min(text::width(show::one_line(row.profile)), kProfileMax));
    }
    name_cols = std::min(name_cols, width > kLead ? width - kLead : 1);
    const auto room_beside = [&](std::size_t profile) {
        const auto used = kLead + name_cols + kGap + (profile == 0 ? 0 : profile + kGap);
        return width > used ? width - used : 0;
    };
    if (one_profile_ || room_beside(profile_cols) < kStateMin) {
        profile_cols = 0;
    }

    std::vector<std::string> out{std::move(head)};
    const auto [view, below] = lines_in_view(lines, at, std::max<std::size_t>(max_rows, 1));
    for (const auto& line : view) {
        if (line.kind == Kind::heading) {
            const auto group = group_of(rows_[line.group]).second;
            out.push_back(
                "   " + style.paint(Tone::bold, text::truncate(group, width > 3 ? width - 3 : 1)));
            continue;
        }
        const auto& row = rows_[line.n];
        const bool here = line.n == marked;
        const auto tone = here                      ? std::optional{Tone::bold}
                          : row.idle || row.cut_off ? std::optional{Tone::dim}
                                                    : std::nullopt;
        auto text = " " + (here ? style.paint(Tone::cyan, "▸") : " ") + " " +
                    (row.current ? style.paint(Tone::green, "✓") : " ") + " ";
        const auto name = text::truncate(row.name, name_cols);
        text += tone ? style.paint(*tone, name) : name;
        auto blank = name_cols - text::width(name) + kGap; // before what follows, if anything does
        const auto add = [&](std::string_view cell, std::size_t cols) {
            if (!cell.empty()) {
                text += std::string(blank, ' ') + style.paint(Tone::dim, cell);
                blank = 0;
            }
            blank += cols - text::width(cell) + kGap;
        };
        if (profile_cols > 0) {
            add(text::truncate(show::one_line(row.profile), profile_cols), profile_cols);
        }
        const auto room = room_beside(profile_cols);
        add(in_cols(row.state, room), room);
        out.push_back(std::move(text));
    }
    if (!below.empty() && max_rows > 2) {
        std::string names;
        std::size_t more = 0;
        for (const auto& line : below) {
            if (line.kind == Kind::row) {
                names += (more++ == 0 ? "" : ", ") + rows_[line.n].name;
            }
        }
        out.push_back(style.paint(
            Tone::dim, text::truncate(std::format("   ↓ {} more: {}", more, names), width)));
    }
    return out;
}

} // namespace lol::ui
