#include "lol/ui/report.hpp"

#include "lol/ui/format.hpp"
#include "lol/ui/text.hpp"

#include <format>

namespace lol::ui {

namespace {

constexpr std::size_t kLabelCols = 10;

void section(std::vector<std::string>& out,
             std::string_view label,
             const std::vector<std::string>& items,
             std::size_t width,
             const Style& style) {
    if (items.empty()) {
        return;
    }
    std::string body;
    for (const auto& item : items) {
        if (!body.empty()) {
            body += " · ";
        }
        body += text::sanitize(item);
    }
    const auto room = width > kLabelCols + 10 ? width - kLabelCols : 10;
    const auto lines = text::wrap(body, room);
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto head = i == 0 ? style.paint(Tone::bold, text::fit(label, kLabelCols))
                                 : std::string(kLabelCols, ' ');
        out.push_back(head + lines[i]);
    }
}

} // namespace

std::vector<std::string> render_report(const Report& r, std::size_t width, const Style& style) {
    std::vector<std::string> out;
    int merged = 0;
    for (const auto& pr : r.prs) {
        merged += pr.state == "merged" ? 1 : 0;
    }
    std::string head = text::sanitize(r.outcome);
    head += " · " + show::duration(r.elapsed);
    head += " · " + show::tokens(r.tokens) + " tok";
    if (r.tokens_subs > 0) {
        head += " (subs " + show::tokens(r.tokens_subs) + ")";
    }
    if (r.cost.subscription) {
        head += " · sub";
        if (r.cost.api_usd) {
            head += " ≈ " + show::money_short(*r.cost.api_usd) + " API";
        }
    } else if (r.cost.usd) {
        head += " · " + show::money(*r.cost.usd);
    }
    if (merged > 0) {
        head += std::format(" · {} PR{} merged", merged, merged == 1 ? "" : "s");
    }
    const auto tone = r.outcome.starts_with("done") ? Tone::green : Tone::yellow;
    out.push_back(style.paint(tone, text::truncate(head, width)));

    std::vector<std::string> prs;
    prs.reserve(r.prs.size());
    for (const auto& pr : r.prs) {
        prs.push_back(std::format("#{} {}", pr.number, pr.state));
    }
    section(out, "changed", r.changed, width, style);
    section(out, "verified", r.verified, width, style);
    section(out, "PRs", prs, width, style);
    section(out, "decisions", r.decisions, width, style);
    section(out, "deferred", r.deferred, width, style);
    return out;
}

bool HeadlessStatus::due(const std::string& line, std::chrono::steady_clock::time_point now) {
    if (printed_at_ && line == last_ && now - *printed_at_ < every_) {
        return false;
    }
    last_ = line;
    printed_at_ = now;
    return true;
}

} // namespace lol::ui
