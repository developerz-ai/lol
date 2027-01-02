#include "lol/ui/report.hpp"

#include "lol/ui/format.hpp"
#include "lol/ui/text.hpp"

#include <algorithm>
#include <format>

namespace lol::ui {

namespace {

constexpr std::size_t kLabelCols = 10;
constexpr std::size_t kNarrow = 60; // below it the items stand under their label, not beside it

std::size_t stands_in(std::string_view line) {
    return std::min(line.find_first_not_of(' '), line.size());
}

void section(std::vector<std::string>& out,
             std::string_view label,
             const std::vector<std::string>& items,
             std::size_t width,
             const Style& style) {
    if (items.empty()) {
        return;
    }
    const auto tone = [&](std::string_view s) {
        const auto bold = style.paint(Tone::bold, s);
        return label == "failed" ? style.paint(Tone::red, bold) : bold;
    };
    std::string row;
    for (const auto& item : items) {
        row += (row.empty() ? "" : " · ") + text::sanitize(item);
    }
    if (kLabelCols + text::width(row) <= width && !row.contains('\n')) {
        out.push_back(tone(text::fit(label, kLabelCols)) + row);
        return;
    }
    const auto indent = width < kNarrow ? 2 : kLabelCols;
    auto lead = tone(text::fit(label, kLabelCols));
    if (width < kNarrow) {
        out.push_back(tone(label));
        lead = std::string(indent, ' ');
    }
    for (const auto& item : items) {
        const auto safe = text::sanitize(item); // outlives the views lines() returns
        const auto lines = text::lines(safe);
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const auto line = lines[i];
            const auto in = stands_in(line);
            // The rest of a broken line stands in from it, but not as what it heads does.
            const bool heads = i + 1 < lines.size() && stands_in(lines[i + 1]) > in;
            for (const auto& part :
                 text::wrap_line(line, width - std::min(width, indent), heads ? in : in + 2)) {
                out.push_back(lead + part);
                lead = std::string(indent, ' ');
            }
        }
    }
}

// `#12 merged`, `#13 open https://…`: one that waits for a person says where it is, and so does the
// only one.
std::vector<std::string> pr_items(const std::vector<PrOutcome>& prs) {
    std::vector<std::string> out;
    out.reserve(prs.size());
    for (const auto& pr : prs) {
        const bool tells = !pr.url.empty() && (pr.state != "merged" || prs.size() == 1);
        out.push_back(
            std::format("{}#{} {}{}", pr.repo, pr.number, pr.state, tells ? " " + pr.url : ""));
    }
    return out;
}

} // namespace

std::string report_head(const Report& r, std::size_t width, const Style& style) {
    const auto merged = std::ranges::count(r.prs, "merged", &PrOutcome::state);
    const auto open = std::ranges::count_if(r.prs, [](const PrOutcome& pr) {
        return pr.state == "open" || pr.state == "waits for review";
    });
    // What a reader wants first stands first: a narrow row loses its end.
    std::string head = text::sanitize(r.outcome);
    if (merged > 0) {
        head += std::format(" · {} PR{} merged", merged, merged == 1 ? "" : "s");
    }
    if (open > 0) {
        head += merged > 0 ? std::format(" · {} open", open)
                           : std::format(" · {} PR{} open", open, open == 1 ? "" : "s");
    }
    if (!r.plain && r.outcome == "done" && r.running && r.running->empty()) {
        head += " · safe to close";
    }
    head += " · " + show::duration(r.elapsed);
    if (r.cost.usd) {
        head += " · " + show::money(*r.cost.usd, r.cost.estimated);
    }
    head += " · " + show::tokens(r.tokens) + " tok";
    if (r.tokens_subs > 0) {
        head += " (subs " + show::tokens(r.tokens_subs) + ")";
    }
    const auto tone = r.outcome.starts_with("done") ? Tone::green : Tone::bold;
    return style.paint(tone, text::truncate(head, width));
}

std::vector<std::string> render_report(const Report& r, std::size_t width, const Style& style) {
    std::vector<std::string> out;
    section(out, "decided", r.decided, width, style);
    section(out, "unknown", r.unknown, width, style);
    section(out, "deferred", r.deferred, width, style);
    section(out, "plan", r.plan, width, style);
    section(out, "verified", r.verified, width, style);
    section(out, "measured", r.timings, width, style);
    section(out, "changed", r.changed, width, style);
    section(out, "PRs", pr_items(r.prs), width, style);
    section(out, "failed", r.failed, width, style);
    if (r.running && !r.running->empty()) {
        auto running = *r.running;
        running.back() +=
            running.size() == 1 ? " (ends when you close lol)" : " (they end when you close lol)";
        section(out, "running", running, width, style);
    }
    out.push_back(report_head(r, width, style));
    return out;
}

} // namespace lol::ui
