#include "lol/agent/pr_ledger.hpp"

#include "lol/agent/history.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>
#include <utility>

namespace lol::agent {

namespace json = boost::json;

namespace {

std::string short_sha(std::string_view sha) {
    return std::string(sha.substr(0, 12));
}

// A set field wins over an unset one.
void take(std::string& into, const std::string& from) {
    if (!from.empty()) {
        into = from;
    }
}

template <typename T>
void union_into(std::vector<T>& into, const std::vector<T>& from) {
    for (const auto& item : from) {
        if (!std::ranges::contains(into, item)) {
            into.push_back(item);
        }
    }
}

int int_at(const json::object& o, std::string_view key, int none) {
    const auto* v = o.if_contains(key);
    if (v == nullptr) {
        return none;
    }
    const auto n = v->try_to_number<int>();
    return n ? *n : none;
}

int number_in(std::string_view text) {
    int n = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
    return ec == std::errc{} && end != text.data() ? n : 0;
}

std::string_view line_after(std::string_view text, std::string_view label) {
    for (auto at = text.find(label); at != std::string_view::npos; at = text.find(label, at + 1)) {
        if (at == 0 || text[at - 1] == '\n') {
            auto rest = text.substr(at + label.size());
            return rest.substr(0, rest.find('\n'));
        }
    }
    return {};
}

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

} // namespace

bool same_commit(std::string_view a, std::string_view b) {
    const auto n = std::min(a.size(), b.size());
    return n >= 7 && a.substr(0, n) == b.substr(0, n);
}

std::string_view state_shown(const PrEntry& e) {
    return e.in_review && e.state == "open" ? "waits for review" : std::string_view(e.state);
}

std::string ledger_line(const PrEntry& e) {
    std::string out = std::format("#{} {}", e.number, e.state.empty() ? "open" : state_shown(e));
    if (!e.base.empty()) {
        out += " base=" + e.base;
    }
    if (!e.head_sha.empty()) {
        out += " head=" + short_sha(e.head_sha);
    }
    if (!e.gate_cmd.empty()) {
        out += std::format(" gate=\"{}\"→{}", e.gate_cmd, e.gate_exit);
        // A result proves the head it ran on, not one pushed since.
        if (!e.gate_sha.empty() && !e.head_sha.empty() && !same_commit(e.gate_sha, e.head_sha)) {
            out += std::format(" (stale: ran on {})", short_sha(e.gate_sha));
        }
    }
    if (!e.ci.empty()) {
        out += " ci=" + e.ci;
    }
    if (e.review_round > 0) {
        out += std::format(" round={}", e.review_round);
    }
    if (!e.merged_at.empty()) {
        out += " merged=" + e.merged_at;
    }
    if (!e.dependents.empty()) {
        std::string deps;
        for (const auto d : e.dependents) {
            deps += std::format("{}#{}", deps.empty() ? "" : ",", d);
        }
        out += " deps=" + deps;
    }
    if (!e.reviews.empty()) {
        const auto& last = e.reviews.back();
        out += std::format(" reviews={} (last: {} findings, {} open @{} by {})",
                           e.reviews.size(),
                           last.findings,
                           last.open,
                           short_sha(last.head_sha),
                           last.reviewer_model.empty() ? "?" : last.reviewer_model);
    }
    return out;
}

void PrLedger::upsert(const PrEntry& entry) {
    if (entry.number <= 0) {
        return;
    }
    std::function<void(const PrEntry&)> notify;
    PrEntry merged_now;
    {
        std::scoped_lock lock(mu_);
        auto it = std::ranges::lower_bound(entries_, entry.number, {}, &PrEntry::number);
        if (it == entries_.end() || it->number != entry.number) {
            it = entries_.insert(it, PrEntry{.number = entry.number});
        }
        auto& e = *it;
        const bool was_merged = e.state == "merged";
        take(e.base, entry.base);
        if (!was_merged) { // merged is final: a status read before the merge says nothing new
            take(e.state, entry.state);
        }
        const bool moved = !entry.head_sha.empty() && entry.head_sha != e.head_sha &&
                           !same_commit(entry.head_sha, e.head_sha);
        if (moved && !e.head_sha.empty()) {
            e.ci.clear(); // the verdict was of the old head; the new one has none until read
        }
        take(e.ci, entry.ci);
        take(e.merged_at, entry.merged_at);
        take(e.url, entry.url);
        if (e.by.empty()) {
            e.by = entry.by;
        }
        if (!entry.gate_cmd.empty()) {
            e.gate_cmd = entry.gate_cmd;
            e.gate_exit = entry.gate_exit;
            // The head it was read with is the one it ran on; none yet: the first one seen.
            e.gate_sha = !entry.gate_sha.empty() ? entry.gate_sha : entry.head_sha;
        }
        if (moved) {
            // A new head after the first is another round of review and fixes.
            e.review_round += e.head_sha.empty() ? 0 : 1;
            if (e.head_sha.empty() && e.gate_sha.empty() && !e.gate_cmd.empty()) {
                e.gate_sha = entry.head_sha; // the gate ran before the PR was opened on it
            }
            e.head_sha = entry.head_sha;
        }
        e.review_round = std::max(e.review_round, entry.review_round);
        union_into(e.dependents, entry.dependents);
        union_into(e.reviews, entry.reviews);
        if (!was_merged && e.state == "merged") {
            e.merged_here = std::chrono::steady_clock::now();
            notify = on_merged_;
            merged_now = e;
        }
    }
    if (notify) {
        notify(merged_now);
    }
}

void PrLedger::note_review(int number, bool waits) {
    const std::scoped_lock lock(mu_);
    const auto it = std::ranges::find(entries_, number, &PrEntry::number);
    if (it != entries_.end()) {
        it->in_review = waits;
    }
}

std::vector<PrEntry> PrLedger::entries() const {
    std::scoped_lock lock(mu_);
    return entries_;
}

std::optional<PrEntry> PrLedger::find(int number) const {
    std::scoped_lock lock(mu_);
    const auto it = std::ranges::lower_bound(entries_, number, {}, &PrEntry::number);
    return it != entries_.end() && it->number == number ? std::optional{*it} : std::nullopt;
}

std::vector<std::string> PrLedger::lines() const {
    std::vector<std::string> out;
    for (const auto& e : entries()) {
        out.push_back(ledger_line(e));
    }
    return out;
}

std::size_t PrLedger::size() const {
    std::scoped_lock lock(mu_);
    return entries_.size();
}

void PrLedger::reset(std::vector<PrEntry> entries) {
    std::ranges::sort(entries, {}, &PrEntry::number);
    std::scoped_lock lock(mu_);
    entries_ = std::move(entries);
}

void PrLedger::set_on_merged(std::function<void(const PrEntry&)> on_merged) {
    std::scoped_lock lock(mu_);
    on_merged_ = std::move(on_merged);
}

json::array to_json(const std::vector<PrEntry>& entries) {
    json::array out;
    for (const auto& e : entries) {
        json::array reviews;
        for (const auto& r : e.reviews) {
            reviews.push_back(json::object{{"head_sha", r.head_sha},
                                           {"reviewer_model", r.reviewer_model},
                                           {"findings", r.findings},
                                           {"open", r.open}});
        }
        out.push_back(
            json::object{{"number", e.number},
                         {"base", e.base},
                         {"head_sha", e.head_sha},
                         {"state", e.state},
                         {"gate_cmd", e.gate_cmd},
                         {"gate_exit", e.gate_exit},
                         {"gate_sha", e.gate_sha},
                         {"ci", e.ci},
                         {"review_round", e.review_round},
                         {"merged_at", e.merged_at},
                         {"dependents", json::array(e.dependents.begin(), e.dependents.end())},
                         {"reviews", std::move(reviews)},
                         {"url", e.url},
                         {"by", e.by}});
    }
    return out;
}

std::vector<PrEntry> pr_entries_from(const json::value& value) {
    std::vector<PrEntry> out;
    const auto* items = value.if_array();
    if (items == nullptr) {
        return out;
    }
    for (const auto& item : *items) {
        const auto* o = item.if_object();
        if (o == nullptr || int_at(*o, "number", 0) <= 0) {
            continue;
        }
        PrEntry e{.number = int_at(*o, "number", 0),
                  .base = string_arg(*o, "base"),
                  .head_sha = string_arg(*o, "head_sha"),
                  .state = string_arg(*o, "state"),
                  .gate_cmd = string_arg(*o, "gate_cmd"),
                  .gate_exit = int_at(*o, "gate_exit", -1),
                  .gate_sha = string_arg(*o, "gate_sha"),
                  .ci = string_arg(*o, "ci"),
                  .review_round = int_at(*o, "review_round", 0),
                  .merged_at = string_arg(*o, "merged_at"),
                  .url = string_arg(*o, "url"),
                  .by = string_arg(*o, "by")};
        if (const auto* deps = o->if_contains("dependents"); deps != nullptr && deps->is_array()) {
            for (const auto& d : deps->get_array()) {
                if (const auto n = d.try_to_number<int>(); n) {
                    e.dependents.push_back(*n);
                }
            }
        }
        if (const auto* rs = o->if_contains("reviews"); rs != nullptr && rs->is_array()) {
            for (const auto& r : rs->get_array()) {
                if (const auto* ro = r.if_object()) {
                    e.reviews.push_back({.head_sha = string_arg(*ro, "head_sha"),
                                         .reviewer_model = string_arg(*ro, "reviewer_model"),
                                         .findings = int_at(*ro, "findings", 0),
                                         .open = int_at(*ro, "open", 0)});
                }
            }
        }
        out.push_back(std::move(e));
    }
    std::ranges::sort(out, {}, &PrEntry::number);
    return out;
}

std::optional<PrEntry> pr_entry_of_status(std::string_view text) {
    const auto pr = line_after(text, "pr: #");
    const int number = number_in(pr);
    if (number <= 0) {
        return std::nullopt;
    }
    PrEntry e{.number = number};
    if (const auto open = pr.find('('); open != std::string_view::npos) {
        const auto close = pr.find(')', open);
        e.state =
            lower(pr.substr(open + 1, close == std::string_view::npos ? 0 : close - open - 1));
    }
    if (const auto url = pr.find(" http"); url != std::string_view::npos) {
        e.url = pr.substr(url + 1, pr.find(' ', url + 1) - url - 1);
    }
    const auto head = line_after(text, "head: ");
    e.head_sha = std::string(head.substr(0, head.find(' ')));
    const auto verdict = line_after(text, "verdict: ");
    e.ci = std::string(verdict.substr(0, verdict.find(" — ")));
    return e;
}

} // namespace lol::agent
