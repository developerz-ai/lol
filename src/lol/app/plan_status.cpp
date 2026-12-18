#include "lol/app/plan_status.hpp"

#include "lol/tools/fs.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>
#include <optional>
#include <unordered_map>
#include <utility>

namespace lol::app {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kStatusMax = std::size_t{1} << 20U; // a status.yml is a few KB

std::string_view trim(std::string_view s) {
    const auto b = s.find_first_not_of(" \t\r");
    if (b == std::string_view::npos) {
        return {};
    }
    return s.substr(b, s.find_last_not_of(" \t\r") - b + 1);
}

std::string unquoted(std::string_view v) {
    v = trim(v);
    if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front()) {
        std::string out;
        for (std::size_t i = 1; i + 1 < v.size(); ++i) {
            if (v[i] == '\\' && v.front() == '"' && i + 2 < v.size()) {
                ++i;
            }
            out += v[i];
        }
        return out;
    }
    return std::string(v);
}

std::string yaml_quoted(std::string_view v) {
    std::string out = "\"";
    for (const char c : v) {
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += c == '\n' ? ' ' : c;
    }
    return out + '"';
}

// A key line at the top level: `key: value`.
std::optional<std::string_view> top_key(std::string_view line) {
    if (line.empty() || line[0] == ' ' || line[0] == '-' || line[0] == '#') {
        return std::nullopt;
    }
    const auto colon = line.find(':');
    return colon == std::string_view::npos ? std::nullopt : std::optional{line.substr(0, colon)};
}

class Doc {
public:
    explicit Doc(std::string_view text) : ends_with_newline_(text.ends_with('\n')) {
        if (ends_with_newline_) {
            text.remove_suffix(1);
        }
        while (true) {
            const auto eol = text.find('\n');
            lines_.emplace_back(text.substr(0, eol));
            if (eol == std::string_view::npos) {
                break;
            }
            text.remove_prefix(eol + 1);
        }
    }

    [[nodiscard]] std::string text() const {
        std::string out;
        for (std::size_t i = 0; i < lines_.size(); ++i) {
            out += lines_[i];
            if (i + 1 < lines_.size() || ends_with_newline_) {
                out += '\n';
            }
        }
        return out;
    }

    // [begin, end) of a top-level key: its line, and the lines under it.
    [[nodiscard]] std::optional<std::pair<std::size_t, std::size_t>>
    section(std::string_view key) const {
        for (std::size_t i = 0; i < lines_.size(); ++i) {
            if (top_key(lines_[i]) == key) {
                auto end = i + 1;
                while (end < lines_.size() && !top_key(lines_[end])) {
                    ++end;
                }
                return std::pair{i, end};
            }
        }
        return std::nullopt;
    }

    // The value of a scalar `key: value  # comment`, unquoted.
    [[nodiscard]] std::optional<std::string> scalar(std::string_view key) const {
        const auto at = section(key);
        if (!at) {
            return std::nullopt;
        }
        return unquoted(value_part(lines_[at->first]).first);
    }

    // Sets a scalar, its comment kept; adds `key: value` at the end when missing.
    void set_scalar(std::string_view key, std::string_view value) {
        const auto at = section(key);
        if (!at) {
            lines_.push_back(std::format("{}: {}", key, value));
            return;
        }
        auto& line = lines_[at->first];
        const auto [old, comment] = value_part(line);
        line = std::format("{}: {}{}", key, value, comment);
    }

    std::vector<std::string>& lines() { return lines_; }

private:
    // `key: value   # note` → {"value", "   # note"}.
    static std::pair<std::string_view, std::string_view> value_part(std::string_view line) {
        auto rest = line.substr(line.find(':') + 1);
        auto hash = std::string_view::npos;
        char quote = 0;
        for (std::size_t i = 0; i < rest.size(); ++i) {
            if (quote != 0) {
                quote = rest[i] == quote ? '\0' : quote;
            } else if (rest[i] == '"' || rest[i] == '\'') {
                quote = rest[i];
            } else if (rest[i] == '#' && i > 0 && (rest[i - 1] == ' ' || rest[i - 1] == '\t')) {
                hash = i;
                break;
            }
        }
        auto value = rest.substr(0, hash);
        auto comment = hash == std::string_view::npos ? std::string_view{} : rest.substr(hash);
        const auto kept = value.find_last_not_of(" \t");
        if (!comment.empty() && kept != std::string_view::npos) {
            comment = rest.substr(kept + 1);
        }
        return {trim(value), comment};
    }

    std::vector<std::string> lines_;
    bool ends_with_newline_;
};

// `{ file: a.md, status: done, percent: 100 }`, each value as written.
class FlowMap {
public:
    static std::optional<FlowMap> parse(std::string_view text) {
        text = trim(text);
        if (!text.starts_with('{') || !text.ends_with('}')) {
            return std::nullopt;
        }
        text = text.substr(1, text.size() - 2);
        FlowMap map;
        int depth = 0;
        char quote = 0;
        std::size_t from = 0;
        for (std::size_t i = 0; i <= text.size(); ++i) {
            const char c = i < text.size() ? text[i] : ',';
            if (quote != 0) {
                quote = c == quote ? '\0' : quote;
                continue;
            }
            if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '[' || c == '{') {
                ++depth;
            } else if (c == ']' || c == '}') {
                --depth;
            } else if (c == ',' && depth == 0) {
                const auto part = trim(text.substr(from, i - from));
                from = i + 1;
                if (part.empty()) {
                    continue;
                }
                const auto colon = part.find(':');
                if (colon == std::string_view::npos) {
                    return std::nullopt;
                }
                map.entries_.emplace_back(std::string(trim(part.substr(0, colon))),
                                          std::string(trim(part.substr(colon + 1))));
            }
        }
        return map;
    }

    [[nodiscard]] std::optional<std::string> get(std::string_view key) const {
        for (const auto& [k, v] : entries_) {
            if (k == key) {
                return unquoted(v);
            }
        }
        return std::nullopt;
    }

    // The value as written: a nested map or list kept byte for byte.
    [[nodiscard]] std::optional<std::string> raw(std::string_view key) const {
        for (const auto& [k, v] : entries_) {
            if (k == key) {
                return v;
            }
        }
        return std::nullopt;
    }

    void set(std::string_view key, std::string value) {
        for (auto& [k, v] : entries_) {
            if (k == key) {
                v = std::move(value);
                return;
            }
        }
        entries_.emplace_back(std::string(key), std::move(value));
    }

    [[nodiscard]] std::string text() const {
        std::string out = "{ ";
        for (std::size_t i = 0; i < entries_.size(); ++i) {
            out +=
                std::format("{}{}: {}", i == 0 ? "" : ", ", entries_[i].first, entries_[i].second);
        }
        return out + " }";
    }

private:
    std::vector<std::pair<std::string, std::string>> entries_;
};

int number_of(std::string_view text) {
    int n = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
    return ec == std::errc{} && end != text.data() ? n : -1;
}

// The flow map a list line holds: `  - { … }`; its prefix kept to write it back.
struct ListMap {
    std::size_t line;
    std::string prefix; // `  - `
    FlowMap map;
};

std::vector<ListMap>
list_maps(std::vector<std::string>& lines, std::size_t begin, std::size_t end) {
    std::vector<ListMap> out;
    for (auto i = begin; i < end; ++i) {
        const std::string_view line = lines[i];
        const auto dash = line.find_first_not_of(' ');
        if (dash == std::string_view::npos || line[dash] != '-') {
            continue;
        }
        const auto brace = line.find('{', dash);
        if (brace == std::string_view::npos) {
            continue;
        }
        if (auto map = FlowMap::parse(line.substr(brace))) {
            out.push_back({i, std::string(line.substr(0, brace)), std::move(*map)});
        }
    }
    return out;
}

// A slice is named by an item that holds its file name, or the name without `.md`.
bool names(std::string_view text, std::string_view file) {
    if (text.contains(file)) {
        return true;
    }
    const auto stem = file.ends_with(".md") ? file.substr(0, file.size() - 3) : file;
    return stem.size() >= 4 && text.contains(stem);
}

void update_slices(Doc& doc, const std::vector<tools::TodoItem>& todo) {
    const auto at = doc.section("slices");
    if (!at) {
        return;
    }
    auto& lines = doc.lines();
    int sum = 0;
    int count = 0;
    bool started = false;
    bool all_done = true;
    for (auto& item : list_maps(lines, at->first + 1, at->second)) {
        const auto file = item.map.get("file");
        if (!file) {
            continue;
        }
        std::size_t total = 0;
        std::size_t done = 0;
        bool working = false;
        for (const auto& t : todo) {
            if (!names(t.text, *file) || t.status == tools::TodoStatus::dropped) {
                continue;
            }
            ++total;
            done += t.status == tools::TodoStatus::done ? 1 : 0;
            working = working || t.status == tools::TodoStatus::in_progress;
        }
        auto status = item.map.get("status").value_or("not_started");
        auto percent = number_of(item.map.get("percent").value_or("0"));
        const bool finished = status == "done" || status == "complete";
        if (total > 0 && !finished && (done > 0 || working)) {
            status = done == total ? "done" : "in_progress";
            percent = std::max(percent, static_cast<int>(done * 100 / total));
            item.map.set("status", status);
            item.map.set("percent", std::to_string(percent));
            lines[item.line] = item.prefix + item.map.text();
        }
        sum += std::max(percent, 0);
        ++count;
        started = started || status != "not_started";
        all_done = all_done && (status == "done" || status == "complete");
    }
    if (count == 0) {
        return;
    }
    doc.set_scalar("percent", std::to_string(sum / count));
    const auto overall = doc.scalar("status").value_or("not_started");
    if (all_done && (overall == "not_started" || overall == "in_progress")) {
        doc.set_scalar("status", "complete");
    } else if (started && overall == "not_started") {
        doc.set_scalar("status", "in_progress");
    }
}

// The lines of a section's value: what `key: []` or `key:` holds, ready for appended items.
std::size_t open_list(Doc& doc, std::string_view key, std::string_view before) {
    auto at = doc.section(key);
    auto& lines = doc.lines();
    if (!at) {
        const auto next = doc.section(before);
        const auto where = next ? next->first : lines.size();
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(where), std::format("{}:", key));
        return where + 1;
    }
    if (trim(lines[at->first].substr(key.size() + 1)) == "[]") {
        lines[at->first] = std::format("{}:", key);
    }
    // After the last line that belongs to it, blank lines left out.
    auto end = at->second;
    while (end > at->first + 1 && trim(lines[end - 1]).empty()) {
        --end;
    }
    return end;
}

// `{ required: true, head: "", reviewers: [], findings: 0, open: 0 }` from the PR's newest
// review; keys the plan added are kept.
std::string review_map(std::string_view old, const agent::PrEntry& pr) {
    auto map = FlowMap::parse(old.empty() ? "{}" : old).value_or(FlowMap{});
    const auto& last = pr.reviews.back();
    std::string reviewers;
    for (const auto& r : pr.reviews) {
        const auto& who = r.reviewer_model.empty() ? std::string("unknown") : r.reviewer_model;
        if (!reviewers.contains(who)) {
            reviewers += (reviewers.empty() ? "" : ", ") + yaml_quoted(who);
        }
    }
    map.set("head", yaml_quoted(last.head_sha));
    map.set("reviewers", "[" + reviewers + "]");
    map.set("findings", std::to_string(last.findings));
    map.set("open", std::to_string(last.open));
    return map.text();
}

// One ledger PR into its entry: by `number:`, else the first planned one (`number: null`) with
// its base, in plan order; else a new entry.
void update_prs(Doc& doc, const std::vector<agent::PrEntry>& prs) {
    if (prs.empty()) {
        return;
    }
    const auto end = open_list(doc, "prs", "evidence");
    auto& lines = doc.lines();
    const auto at = doc.section("prs");
    if (!at) { // open_list made it
        return;
    }
    auto items = list_maps(lines, at->first + 1, end);
    std::unordered_map<int, std::size_t> by_number;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (const auto n = number_of(items[i].map.get("number").value_or("")); n > 0) {
            by_number.emplace(n, i);
        }
    }
    const auto planned = [&](const agent::PrEntry& pr) -> std::optional<std::size_t> {
        for (std::size_t i = 0; i < items.size(); ++i) {
            const auto number = items[i].map.get("number");
            const auto base = items[i].map.get("base");
            const bool open_slot = !number || number == "null" || number == "~" || number->empty();
            if (open_slot && (pr.base.empty() || !base || base == pr.base)) {
                return i;
            }
        }
        return std::nullopt;
    };
    std::vector<std::string> added;
    for (const auto& pr : prs) {
        auto found = by_number.find(pr.number);
        std::optional<std::size_t> index =
            found != by_number.end() ? std::optional{found->second} : planned(pr);
        FlowMap fresh;
        auto& map = index ? items[*index].map : fresh;
        map.set("number", std::to_string(pr.number));
        if (index) {
            by_number.emplace(pr.number, *index);
        }
        map.set("state", pr.state.empty() ? "open" : pr.state);
        if (!pr.base.empty() && !map.get("base")) {
            map.set("base", pr.base);
        }
        if (!pr.ci.empty()) {
            map.set("ci", pr.ci);
        }
        if (!pr.head_sha.empty()) {
            map.set("head", pr.head_sha.substr(0, 12));
        }
        if (!pr.merged_at.empty()) {
            map.set("merged_at", yaml_quoted(pr.merged_at));
        }
        if (!pr.reviews.empty()) {
            map.set("review", review_map(map.raw("review").value_or(""), pr));
        }
        if (index) {
            lines[items[*index].line] = items[*index].prefix + map.text();
        } else {
            added.push_back("  - " + map.text());
        }
    }
    lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(end), added.begin(), added.end());
}

void update_evidence(Doc& doc, const std::vector<std::string>& evidence) {
    if (evidence.empty()) {
        return;
    }
    const auto end = open_list(doc, "evidence", "works");
    auto& lines = doc.lines();
    const auto at = doc.section("evidence");
    if (!at) { // open_list made it
        return;
    }
    std::vector<std::string> known;
    for (auto i = at->first + 1; i < end; ++i) {
        const auto item = trim(lines[i]);
        if (item.starts_with("- ")) {
            known.push_back(unquoted(item.substr(2)));
        }
    }
    std::vector<std::string> added;
    for (const auto& e : evidence) {
        if (!std::ranges::contains(known, e)) {
            known.push_back(e);
            added.push_back("  - " + yaml_quoted(e));
        }
    }
    lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(end), added.begin(), added.end());
}

} // namespace

std::string with_mechanics(std::string_view yml, const PlanStatusFacts& facts) {
    Doc doc(yml);
    update_slices(doc, facts.todo);
    update_prs(doc, facts.prs);
    update_evidence(doc, facts.evidence);
    if (!facts.today.empty()) {
        const auto before = doc.text();
        // Only a change moves the date: a round that learned nothing writes nothing.
        if (before != yml) {
            doc.set_scalar("last_updated", facts.today);
        }
    }
    return doc.text();
}

std::string_view without_env(std::string_view command) {
    const auto word_end = [](std::string_view text) {
        std::size_t i = 0;
        char quote = 0;
        for (; i < text.size(); ++i) {
            const char c = text[i];
            if (quote != 0) {
                quote = c == quote ? '\0' : quote;
            } else if (c == '\'' || c == '"') {
                quote = c;
            } else if (c == ' ' || c == '\t') {
                break;
            }
        }
        return i;
    };
    const auto assignment = [](std::string_view word) {
        const auto eq = word.find('=');
        if (eq == 0 || eq == std::string_view::npos) {
            return false;
        }
        const auto name = word.substr(0, eq);
        const bool lead = std::isalpha(static_cast<unsigned char>(name[0])) != 0 || name[0] == '_';
        return lead && std::ranges::all_of(name, [](char c) {
                   return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
               });
    };
    for (;;) {
        command = trim(command);
        const auto word = command.substr(0, word_end(command));
        if (word.empty() || (!assignment(word) && word != "env")) {
            return command;
        }
        command.remove_prefix(word.size());
    }
}

std::vector<std::string> evidence_of(const std::vector<agent::ProofRecord>& proofs,
                                     const config::Scrubber& scrubber) {
    std::vector<std::string> out;
    for (const auto& p : proofs) {
        const auto& c = p.call;
        if (c.tool != "bash" || c.exit_code != 0) { // a passing command is what proves work
            continue;
        }
        out.push_back(scrubber.scrub(std::format("{} → exit 0", without_env(c.command))));
    }
    return out;
}

std::expected<bool, std::string>
update_plan_status(const fs::path& path, const PlanStatusFacts& facts, tools::PathLocks* locks) {
    const auto held = locks != nullptr ? locks->lock(path) : tools::PathLocks::Held{};
    constexpr int kTries = 3;
    for (int attempt = 0; attempt < kTries; ++attempt) {
        const auto before = tools::stamp_of(path);
        auto text = tools::read_file(path, kStatusMax);
        if (!text) {
            return std::unexpected(text.error());
        }
        const auto updated = with_mechanics(*text, facts);
        if (updated == *text) {
            return false;
        }
        // Another writer (a `sed -i` in bash) since the read: its change is read again, not lost.
        if (tools::stamp_of(path) != before || !before) {
            continue;
        }
        if (auto written = tools::write_atomic(path, updated); !written) {
            return std::unexpected(written.error());
        }
        return true;
    }
    return std::unexpected(std::string("it kept changing while lol updated it; left as it is"));
}

} // namespace lol::app
