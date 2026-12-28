#include "lol/app/plan_status.hpp"

#include "lol/app/log.hpp"
#include "lol/tools/fs.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>
#include <optional>
#include <span>
#include <system_error>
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

std::string_view trim_end(std::string_view s) {
    return s.substr(0, s.find_last_not_of(" \t\r\n") + 1);
}

// A YAML scalar's value: a double-quoted one's escapes read (`\"`, `\\`, `\n`, `\t`), a
// single-quoted one's `''`.
std::string unquoted(std::string_view v) {
    v = trim(v);
    if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front()) {
        std::string out;
        for (std::size_t i = 1; i + 1 < v.size(); ++i) {
            if (v[i] == '\\' && v.front() == '"' && i + 2 < v.size()) {
                const char e = v[++i];
                out += e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e;
            } else if (v[i] == '\'' && v.front() == '\'' && i + 2 < v.size() && v[i + 1] == '\'') {
                out += v[++i];
            } else {
                out += v[i];
            }
        }
        return out;
    }
    return std::string(v);
}

std::string yaml_quoted(std::string_view v) {
    std::string out = "\"";
    for (const char c : v) {
        if (c == '\n' || c == '\r' || c == '\t') { // escaped: its lines are part of what it says
            out += c == '\n' ? "\\n" : c == '\r' ? "\\r" : "\\t";
            continue;
        }
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    return out + '"';
}

// Walks YAML text and tells what is quoted. A quote opens only where a value starts: the one in
// `title: don't merge` is a letter.
class Quotes {
public:
    // Is the character at `i` in a quoted value, its quotes included? `i` moves past an escape.
    bool hold(std::string_view text, std::size_t& i) {
        const char c = text[i];
        if (open_ != 0) {
            // An escaped character is never the closing quote, and `''` is one apostrophe.
            if ((c == '\\' && open_ == '"') ||
                (c == '\'' && open_ == c && text.substr(i + 1).starts_with(c))) {
                ++i;
            } else if (c == open_) {
                open_ = 0;
            }
            last_ = c;
            return true;
        }
        if ((c == '"' || c == '\'') && std::string_view{",:[{"}.contains(last_)) {
            open_ = c;
        }
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
            last_ = c;
        }
        return open_ != 0;
    }

    // Has the text ended in a quote that does not close in it?
    [[nodiscard]] bool open() const { return open_ != 0; }

private:
    char open_ = 0;
    char last_ = ':'; // the last character that is no space; the text begins a value
};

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
        Quotes quotes;
        for (std::size_t i = 0; i < rest.size(); ++i) {
            if (!quotes.hold(rest, i) && rest[i] == '#' && i > 0 &&
                (rest[i - 1] == ' ' || rest[i - 1] == '\t')) {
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
        Quotes quotes;
        std::size_t from = 0;
        for (std::size_t i = 0; i <= text.size(); ++i) {
            if (i < text.size() && quotes.hold(text, i)) {
                continue;
            }
            const char c = i < text.size() ? text[i] : ',';
            if (c == '[' || c == '{') {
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

// Where the bracket or brace opened at `open` closes, quotes and nesting minded; npos if never.
std::size_t closing(std::string_view text, std::size_t open) {
    int depth = 0;
    Quotes quotes;
    for (auto i = open; i < text.size(); ++i) {
        if (quotes.hold(text, i)) {
            continue;
        }
        const char c = text[i];
        if (c == '[' || c == '{') {
            ++depth;
        } else if ((c == ']' || c == '}') && --depth == 0) {
            return i;
        }
    }
    return std::string_view::npos;
}

// The list of flow maps under a top-level key, in either YAML form: a block (`  - { … }` per line,
// a trailing comment kept) or inline on the key's line (`key: [{ … }, { … }]`). Only what was
// changed is written back.
class FlowList {
public:
    struct Item {
        FlowMap map;
        std::size_t line = 0; // block form
        std::string prefix{}; // `  - `
        std::string suffix{}; // `  # why`
        bool changed = false;
    };

    static std::optional<FlowList> read(Doc& doc, std::string_view key) {
        const auto at = doc.section(key);
        if (!at) {
            return std::nullopt;
        }
        FlowList list;
        auto& lines = doc.lines();
        list.end_ = at->second;
        while (list.end_ > at->first + 1 && trim(lines[list.end_ - 1]).empty()) {
            --list.end_;
        }
        const std::string_view head = lines[at->first];
        const auto value = trim(head.substr(head.find(':') + 1));
        if (value.starts_with('[')) {
            list.read_inline(head, head.find('[', head.find(':')), at->first);
            return list;
        }
        for (auto i = at->first + 1; i < at->second; ++i) {
            const std::string_view line = lines[i];
            const auto item = trim(line);
            if (item != "-" && !item.starts_with("- ")) {
                continue; // a comment, a blank line, or a value that goes on
            }
            const auto brace = line.find('{');
            const auto close = brace == std::string_view::npos ? brace : closing(line, brace);
            auto map = close == std::string_view::npos
                           ? std::optional<FlowMap>{}
                           : FlowMap::parse(line.substr(brace, close - brace + 1));
            if (!map) {
                ++list.unreadable_;
                continue;
            }
            list.items_.push_back({.map = std::move(*map),
                                   .line = i,
                                   .prefix = std::string(line.substr(0, brace)),
                                   .suffix = std::string(line.substr(close + 1))});
        }
        return list;
    }

    std::vector<Item>& items() { return items_; }

    // Entries that are no one-line flow map (a block mapping): left as they are, and nothing may
    // be concluded from the list as a whole.
    [[nodiscard]] std::size_t unreadable() const { return unreadable_; }

    void append(FlowMap map) { items_.push_back({.map = std::move(map), .changed = true}); }

    void write(Doc& doc) {
        auto& lines = doc.lines();
        if (inline_line_) {
            if (unreadable_ > 0 || std::ranges::none_of(items_, &Item::changed)) {
                return;
            }
            std::string out;
            for (const auto& item : items_) {
                out += (out.empty() ? "" : ", ") + item.map.text();
            }
            lines[*inline_line_] = std::format("{}[{}]{}", inline_head_, out, inline_tail_);
            return;
        }
        std::vector<std::string> added;
        for (auto& item : items_) {
            if (!item.changed) {
                continue;
            }
            if (item.prefix.empty()) { // as the rows above it are indented: YAML needs the same
                added.push_back(
                    (items_.front().prefix.empty() ? std::string("  - ") : items_.front().prefix) +
                    item.map.text());
            } else {
                lines[item.line] = item.prefix + item.map.text() + item.suffix;
            }
        }
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(end_), added.begin(), added.end());
    }

private:
    void read_inline(std::string_view head, std::size_t open, std::size_t line) {
        const auto close = closing(head, open);
        inline_line_ = line;
        if (close == std::string_view::npos) {
            ++unreadable_;
            return;
        }
        inline_head_ = std::string(head.substr(0, open));
        inline_tail_ = std::string(head.substr(close + 1));
        auto body = head.substr(open + 1, close - open - 1);
        for (;;) {
            const auto next = body.find_first_not_of(" \t\r,"); // `{ … }, ]` ends on separators
            if (next == std::string_view::npos) {
                break;
            }
            body = body.substr(next);
            const auto end = body.starts_with('{') ? closing(body, 0) : std::string_view::npos;
            auto map = end == std::string_view::npos ? std::optional<FlowMap>{}
                                                     : FlowMap::parse(body.substr(0, end + 1));
            if (!map) {
                ++unreadable_;
                return;
            }
            items_.push_back({.map = std::move(*map)});
            body.remove_prefix(end + 1);
        }
    }

    std::vector<Item> items_;
    std::size_t unreadable_ = 0;
    std::size_t end_ = 0; // block form: where appended items go
    std::optional<std::size_t> inline_line_;
    std::string inline_head_{};
    std::string inline_tail_{};
};

// Does `text` hold `name`, and not only as a part of a longer one: `05-api` is not in
// `105-api/01-db.md`, nor `02-ui` in `02-ui-tests`?
bool holds(std::string_view text, std::string_view name) {
    const auto goes_on = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_';
    };
    for (auto at = text.find(name); at != text.npos; at = text.find(name, at + 1)) {
        const auto end = at + name.size();
        if ((at == 0 || !goes_on(text[at - 1])) && (end == text.size() || !goes_on(text[end]))) {
            return true;
        }
    }
    return false;
}

// A slice is named by an item that holds its file name, or the name without `.md`.
bool names(std::string_view text, std::string_view file) {
    const auto stem = file.ends_with(".md") ? file.substr(0, file.size() - 3) : file;
    return holds(text, file) || (stem.size() >= 4 && holds(text, stem));
}

bool finished(std::string_view status) {
    return status == "done" || status == "complete";
}

// Slice status and percent from the todo; the plan's percent and its start. True when every
// slice is done and the list was read whole.
bool update_slices(Doc& doc, const std::vector<tools::TodoItem>& todo) {
    auto list = FlowList::read(doc, "slices");
    if (!list) {
        return false;
    }
    int sum = 0;
    int count = 0;
    bool started = false;
    bool all_done = true;
    for (auto& item : list->items()) {
        const auto file = item.map.get("file");
        if (!file) {
            all_done = false;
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
            done += t.status == tools::TodoStatus::done ? 1U : 0U;
            working = working || t.status == tools::TodoStatus::in_progress;
        }
        auto status = item.map.get("status").value_or("not_started");
        auto percent = number_of(item.map.get("percent").value_or("0"));
        if (total > 0 && !finished(status) && (done > 0 || working)) {
            status = done == total ? "done" : "in_progress";
            percent = std::max(percent, static_cast<int>(done * 100 / total));
            item.map.set("status", status);
            item.map.set("percent", std::to_string(percent));
            item.changed = true;
        }
        sum += finished(status) ? 100 : std::max(percent, 0); // also where none is written
        ++count;
        started = started || status != "not_started";
        all_done = all_done && finished(status);
    }
    list->write(doc);
    if (count == 0) {
        return false;
    }
    doc.set_scalar("percent", std::to_string(sum / count));
    if (started && doc.scalar("status").value_or("not_started") == "not_started") {
        doc.set_scalar("status", "in_progress");
    }
    return all_done && list->unreadable() == 0;
}

// The lines of a section's value: what `key: []`, `key: null` or `key:` holds, ready for appended
// items.
void open_list(Doc& doc, std::string_view key, std::string_view before) {
    auto at = doc.section(key);
    auto& lines = doc.lines();
    if (!at) {
        const auto next = doc.section(before);
        const auto where = next ? next->first : lines.size();
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(where), std::format("{}:", key));
        return;
    }
    const std::string_view head = lines[at->first];
    if (const auto value = trim(head.substr(key.size() + 1));
        value == "[]" || value == "null" || value == "~") {
        lines[at->first] = std::format("{}:", key);
    }
}

// `{ required: true, head: "", reviewers: [], findings: 0, open: 0 }` from the PR's newest
// review; keys the plan added are kept.
std::string review_map(std::string_view old, const agent::PrEntry& pr) {
    auto map = FlowMap::parse(old.empty() ? "{}" : old).value_or(FlowMap{});
    const auto& last = pr.reviews.back();
    std::string reviewers;
    for (const auto& r : pr.reviews) {
        // In its quotes: `z/glm-5` is no part of `z/glm-5.2`.
        const auto who = yaml_quoted(r.reviewer_model.empty() ? "unknown" : r.reviewer_model);
        if (!reviewers.contains(who)) {
            reviewers += (reviewers.empty() ? "" : ", ") + who;
        }
    }
    map.set("head", yaml_quoted(last.head_sha));
    map.set("reviewers", "[" + reviewers + "]");
    map.set("findings", std::to_string(last.findings));
    map.set("open", std::to_string(last.open));
    return map.text();
}

bool open_slot(const FlowMap& map) {
    const auto number = map.get("number");
    return !number || number == "null" || number == "~" || number->empty();
}

// One ledger PR into its entry: by `number:`; else the one planned entry (`number: null`) with
// its base, when exactly one has it: with two, which worker's PR this is cannot be told, and a
// new entry beats a wrong one. True when the plan's PRs landed: one merged at least, and none
// open or planned; a PR closed unmerged beside a merged one was abandoned for it.
bool update_prs(Doc& doc, const std::vector<agent::PrEntry>& prs) {
    if (!prs.empty()) {
        open_list(doc, "prs", "evidence");
    }
    auto list = FlowList::read(doc, "prs");
    if (!list) {
        return true; // a plan with no PRs of its own
    }
    auto& items = list->items();
    std::unordered_map<int, std::size_t> by_number;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (const auto n = number_of(items[i].map.get("number").value_or("")); n > 0) {
            by_number.emplace(n, i);
        }
    }
    const auto planned = [&](const agent::PrEntry& pr) -> std::optional<std::size_t> {
        std::optional<std::size_t> only;
        for (std::size_t i = 0; i < items.size() && !pr.base.empty(); ++i) {
            if (open_slot(items[i].map) && items[i].map.get("base") == pr.base) {
                if (only) {
                    return std::nullopt; // two candidates: no guess
                }
                only = i;
            }
        }
        return only;
    };
    for (const auto& pr : prs) {
        const auto found = by_number.find(pr.number);
        auto index = found != by_number.end() ? std::optional{found->second} : planned(pr);
        if (!index) {
            list->append(FlowMap{});
            index = items.size() - 1;
        }
        auto& item = items[*index];
        by_number.emplace(pr.number, *index);
        auto& map = item.map;
        const auto before = map.text();
        map.set("number", std::to_string(pr.number));
        if (map.get("state") != "merged") { // for good, whatever a later run has not read yet
            map.set("state", pr.state == "merged" || pr.state == "closed" ? pr.state : "open");
        }
        if (!pr.base.empty() && !map.get("base")) {
            map.set("base", pr.base);
        }
        if (!pr.ci.empty()) { // `blocked: billing` is no plain scalar
            map.set("ci", yaml_quoted(pr.ci));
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
        item.changed = item.changed || map.text() != before;
    }
    list->write(doc);
    const auto state_is = [](std::string_view want) {
        return [want](const FlowList::Item& item) { return item.map.get("state") == want; };
    };
    const auto settled = [](const FlowList::Item& item) {
        const auto state = item.map.get("state").value_or("");
        return state == "merged" || state == "closed";
    };
    return list->unreadable() == 0 &&
           (items.empty() || std::ranges::any_of(items, state_is("merged"))) &&
           std::ranges::all_of(items, settled);
}

// An evidence line as it is compared and written: trimmed, its line breaks kept (yaml_quoted
// escapes them), so `make test` and `make lint` on two lines stay two commands.
std::string proof_text(std::string_view text) {
    return std::string(trim(text));
}

// Where the flow list opened at `open` closes in `text` (lines joined with '\n'), quotes and
// nesting minded; or that it does not close in it, or holds a comment before it does.
constexpr std::size_t kUnclosed = std::string::npos;
constexpr std::size_t kCommented = std::string::npos - 1;

std::size_t list_end(std::string_view text, std::size_t from) {
    int depth = 0;
    Quotes quotes;
    for (auto i = from; i < text.size(); ++i) {
        if (quotes.hold(text, i)) {
            continue;
        }
        const char c = text[i];
        if (c == '#' && i > 0 &&
            (text[i - 1] == ' ' || text[i - 1] == '\t' || text[i - 1] == '\n')) {
            return kCommented;
        }
        if (c == '[' || c == '{') {
            ++depth;
        } else if ((c == ']' || c == '}') && --depth == 0) {
            return i;
        }
    }
    return kUnclosed;
}

// `key: ["a", b]`, on one line or several, → a block list under `key:`, so items can be appended.
// False when the list is in a form items cannot be appended to (a flow list that never closes):
// it is left as written.
bool block_form(Doc& doc, std::string_view key) {
    const auto at = doc.section(key);
    if (!at) {
        return true;
    }
    auto& lines = doc.lines();
    const std::string& head = lines[at->first];
    const auto colon = head.find(':');
    if (!trim(head.substr(colon + 1)).starts_with('[')) {
        return true; // a block list (or empty) already
    }
    // The flow list with the lines it runs over. A comment inside it (`# checked`, `# ]`) is left
    // as written with the list: read past, it would be taken for a proof or for the list's end.
    std::string text = head;
    std::size_t last = at->first;
    const auto open = head.find('[', colon);
    auto close = list_end(text, open);
    while (close == kUnclosed && last + 1 < at->second) {
        text += '\n' + lines[++last];
        close = list_end(text, open);
    }
    if (close == kUnclosed || close == kCommented) {
        return false;
    }
    std::vector<std::string> items;
    std::string flat = text.substr(open + 1, close - open - 1);
    std::ranges::replace(flat, '\n', ' '); // a line break in a flow list is a space
    const std::string_view body = flat;
    Quotes quotes;
    int depth = 0; // a comma in a nested map or list is a part of its item
    std::size_t from = 0;
    for (std::size_t i = 0; i <= body.size(); ++i) {
        if (i < body.size() && quotes.hold(body, i)) {
            continue;
        }
        const char c = i < body.size() ? body[i] : ',';
        if (c == '[' || c == '{') {
            ++depth;
        } else if (c == ']' || c == '}') {
            --depth;
        } else if (c == ',' && depth == 0) {
            if (const auto item = trim(body.substr(from, i - from)); !item.empty()) {
                items.push_back("  - " + yaml_quoted(unquoted(item)));
            }
            from = i + 1;
        }
    }
    const auto first = static_cast<std::ptrdiff_t>(at->first);
    const auto key_line = std::format("{}:{}", key, std::string_view{text}.substr(close + 1));
    lines.erase(lines.begin() + first, lines.begin() + static_cast<std::ptrdiff_t>(last + 1));
    lines.insert(lines.begin() + first, key_line);
    lines.insert(lines.begin() + first + 1, items.begin(), items.end());
    return true;
}

void update_evidence(Doc& doc, const std::vector<std::string>& evidence) {
    if (evidence.empty()) {
        return;
    }
    open_list(doc, "evidence", "works");
    if (!block_form(doc, "evidence")) {
        return; // appended to, it would be YAML no reader takes
    }
    auto& lines = doc.lines();
    const auto at = doc.section("evidence");
    if (!at) { // open_list made it
        return;
    }
    auto end = at->second; // after its last line, blank lines left out
    while (end > at->first + 1 && trim(lines[end - 1]).empty()) {
        --end;
    }
    std::vector<std::string> known;
    std::string dash = "  - "; // as deep as the items that are there: YAML needs the same
    for (auto i = at->first + 1; i < end; ++i) {
        const auto item = trim(lines[i]);
        if (item.starts_with("- ")) {
            if (known.empty()) {
                dash = lines[i].substr(0, lines[i].find('-')) + "- ";
            }
            known.push_back(proof_text(unquoted(item.substr(2))));
        }
    }
    std::vector<std::string> added;
    for (const auto& e : evidence) {
        if (auto line = proof_text(e); !std::ranges::contains(known, line)) {
            added.push_back(dash + yaml_quoted(line));
            known.push_back(std::move(line));
        }
    }
    lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(end), added.begin(), added.end());
}

// A list entry without its YAML: the quotes, with a comment behind them. A bare one stays whole: in
// `PR #20 failed` the number is no comment to whoever wrote it.
std::string entry_text(std::string_view raw) {
    std::size_t end = 0;
    Quotes quotes;
    while (end < raw.size() && quotes.hold(raw, end)) {
        ++end;
    }
    const auto behind = trim(raw.substr(std::min(end, raw.size())));
    return unquoted(end > 0 && behind.starts_with('#') ? raw.substr(0, end) : raw);
}

// `|`, `>-`, `|2-  # why`: the lines below are the entry, to the letter.
bool block_mark(std::string_view entry) {
    const auto mark = entry.substr(0, entry.find(' '));
    const auto behind = trim(entry.substr(mark.size()));
    return (mark.starts_with('|') || mark.starts_with('>')) &&
           mark.find_first_not_of("+-123456789", 1) == std::string_view::npos &&
           (behind.empty() || behind.starts_with('#'));
}

// How deep the text of a block stands in an entry at `indent`: as its mark says (`|2`), else as
// deep as its line that is the least so: npos, until those are read.
std::size_t block_margin(std::string_view mark, std::size_t indent) {
    const auto digit = mark.substr(0, mark.find(' ')).find_first_of("123456789");
    return digit == std::string_view::npos ? digit
                                           : indent + static_cast<std::size_t>(mark[digit] - '0');
}

// The lines of a block, each without the first `margin` characters.
std::string outdented(std::string_view block, std::size_t margin) {
    block = trim_end(block);
    std::string out;
    while (!block.empty()) {
        const auto line = block.substr(0, block.find('\n'));
        block.remove_prefix(std::min(block.size(), line.size() + 1));
        out += line.substr(std::min(margin, line.size()));
        out += block.empty() ? "" : "\n";
    }
    return out;
}

bool ends_in_quote(std::string_view raw) {
    Quotes quotes;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        (void)quotes.hold(raw, i);
    }
    return quotes.open();
}

// The entries of a list of words under a top-level key, as they stand in the file.
std::expected<std::vector<std::string>, std::string> entries_of(Doc& doc, std::string_view key) {
    if (!block_form(doc, key)) {
        return std::unexpected(std::format("`{}` never closes, or has a comment in it", key));
    }
    std::vector<std::string> out;
    const auto at = doc.section(key);
    if (!at) {
        return out;
    }
    const auto no_list = [key] { return std::unexpected(std::format("`{}` is no list", key)); };
    if (const auto value = doc.scalar(key).value_or("");
        !value.empty() && value != "null" && value != "~") {
        return no_list();
    }
    auto indent = std::string_view::npos; // the entries': a dash further in is a part of one
    std::optional<std::size_t> margin;    // of the block that the last entry is
    const auto close = [&] {
        if (!out.empty()) {
            out.back() = margin ? outdented(out.back(), *margin) : entry_text(out.back());
        }
    };
    const auto under = std::span(doc.lines()).first(at->second).subspan(at->first + 1);
    for (const std::string_view line : under) {
        const auto text = trim(line);
        const auto deep = line.find_first_not_of(" \t\r"); // npos: a blank line
        if (margin && deep > indent) {
            margin = std::min(*margin, deep);
            out.back() += trim_end(line); // folded ones keep their breaks too: nothing is lost
            out.back() += '\n';
            continue;
        }
        if (text.empty() ||
            (text.starts_with('#') && (out.empty() || margin || !ends_in_quote(out.back())))) {
            continue;
        }
        if ((text == "-" || text.starts_with("- ")) && deep <= indent) {
            close();
            indent = deep;
            const auto entry = trim(text.substr(1));
            margin = block_mark(entry) ? std::optional{block_margin(entry, indent)} : std::nullopt;
            out.emplace_back(margin ? std::string_view{} : entry);
        } else if (out.empty()) {
            return no_list();
        } else { // it goes on
            out.back() += ' ';
            out.back() += text;
        }
    }
    close();
    return out;
}

} // namespace

std::string with_mechanics(std::string_view yml, const PlanStatusFacts& facts) {
    Doc doc(yml);
    const bool slices_done = update_slices(doc, facts.todo);
    const bool prs_landed = update_prs(doc, facts.prs);
    update_evidence(doc, facts.evidence);
    // Complete only when every slice is done and every PR of the plan landed: a done slice
    // whose PR is still open is work in flight, also when it was ticked before the PR was opened.
    const auto overall = doc.scalar("status").value_or("not_started");
    const bool one_open = std::ranges::any_of(facts.prs, [](const agent::PrEntry& pr) {
        return !pr.state.empty() && pr.state != "merged" && pr.state != "closed";
    });
    if (slices_done && prs_landed && (overall == "not_started" || overall == "in_progress")) {
        doc.set_scalar("status", "complete");
    } else if (overall == "complete" && one_open) {
        doc.set_scalar("status", "in_progress");
    }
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

std::optional<fs::path> plan_dir_of(const fs::path& repo,
                                    const fs::path& cwd,
                                    std::string_view dir,
                                    std::string_view goal) {
    const auto& root = repo.empty() ? cwd : repo;
    for (const auto& [words, from] :
         {std::pair{dir, &root}, std::pair{goal, &cwd}, std::pair{goal, &root}}) {
        const auto status = agent::plan_status_in(words, *from);
        if (!status) {
            continue;
        }
        auto found = status->parent_path().lexically_normal();
        // A goal may name the plan of another checkout: that one is not this run's.
        const auto inside = found.lexically_relative(root.lexically_normal());
        if (!inside.empty() && *inside.begin() != "..") {
            return found;
        }
    }
    return std::nullopt;
}

LearnedLists learned_in(std::string_view yml) {
    Doc doc(yml);
    LearnedLists out;
    if (const auto status = doc.scalar("status").value_or("");
        finished(status) || status == "superseded") {
        return out;
    }
    const auto read = [&](std::string_view key, std::vector<std::string>& into) {
        if (auto entries = entries_of(doc, key)) {
            into = std::move(*entries);
        } else {
            out.unreadable.push_back(std::move(entries.error()));
        }
    };
    read("works", out.lists.works);
    read("tried_failed", out.lists.tried_failed);
    return out;
}

agent::Learned learned_so_far(const fs::path& repo,
                              const fs::path& cwd,
                              std::string_view dir,
                              std::string_view goal) {
    const auto plan = plan_dir_of(repo, cwd, dir, goal);
    if (!plan) {
        return {};
    }
    const auto path = *plan / "status.yml";
    const auto left_out = [&path](std::string_view why) {
        log::warn(
            "plan status {}: new workers are not told all it learned: {}", path.string(), why);
    };
    const auto text = tools::read_file(path, kStatusMax);
    if (!text) {
        left_out(text.error());
        return {};
    }
    auto learned = learned_in(*text);
    std::ranges::for_each(learned.unreadable, left_out);
    learned.lists.from = path;
    return std::move(learned.lists);
}

} // namespace lol::app
