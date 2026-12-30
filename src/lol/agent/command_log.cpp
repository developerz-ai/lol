#include "lol/agent/command_log.hpp"

#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"
#include "lol/config/scrub.hpp"
#include "lol/guards/guards.hpp"

#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <ranges>

namespace lol::agent {

namespace {

constexpr std::size_t kCommandMax = 1000;

// A cut goes where a word ends, when one does nearby.
constexpr std::size_t kWordMax = 200;

std::string_view head_of(std::string_view text, std::size_t max) {
    const auto head = utf8_prefix(text, max);
    const auto gap = head.find_last_of(" \t\n");
    return gap != std::string_view::npos && head.size() - gap <= kWordMax ? head.substr(0, gap)
                                                                          : head;
}

std::string_view tail_of(std::string_view text, std::size_t max) {
    auto tail = text.substr(text.size() - std::min(text.size(), max));
    if (const auto gap = tail.find_first_of(" \t\n"); gap < kWordMax) {
        return tail.substr(gap + 1);
    }
    while (!tail.empty() && (static_cast<unsigned char>(tail.front()) & 0xC0U) == 0x80U) {
        tail.remove_prefix(1);
    }
    return tail;
}

constexpr std::string_view kGap = " … ";

// Does a file tool's call name a .env file, by `path` or whatever a model calls it?
bool of_env_file(std::string_view tool, const std::string& command) {
    if (tool != "read" && tool != "write" && tool != "edit") {
        return false;
    }
    boost::system::error_code ec;
    const auto args = boost::json::parse(command, ec);
    if (ec || !args.is_object()) {
        return false;
    }
    const auto named = [](const boost::json::value& v) {
        const std::string_view text = v.is_string() ? std::string_view(v.get_string()) : "";
        return !text.contains('\n') && guards::env_file(text);
    };
    return std::ranges::any_of(args.get_object(), [&](const boost::json::key_value_pair& arg) {
        const auto& v = arg.value();
        return named(v) || (v.is_array() && std::ranges::any_of(v.get_array(), named));
    });
}

std::uint64_t fact_of(const CommandRecord& c) {
    return fnv1a(std::format("{}\x1f{}\x1f{}\x1f{}\x1f{}\x1f{}",
                             c.agent,
                             c.tool,
                             c.command,
                             c.exit_code,
                             c.of_tree ? c.epoch : 0, // the same page after an edit is no news
                             c.result));
}

// The set of outcomes, not their order: re-running the same failing checks in turn is no new
// evidence.
std::uint64_t hash_of(const std::set<std::uint64_t>& facts) {
    auto h = fnv1a("");
    for (const auto fact : facts) {
        h = fnv1a(std::to_string(fact), h);
    }
    return h;
}

// Reading and searching; everything else did something.
bool only_looked(const CommandRecord& record) {
    static constexpr std::array<std::string_view, 7> kLooking{
        "read", "grep", "glob", "web", "skill", "todo", "pr"};
    if (record.tool == "mcp") { // `command` is the call's arguments as compact JSON
        return !record.command.contains(R"("action":"call")");
    }
    return std::ranges::find(kLooking, record.tool) != kLooking.end();
}

} // namespace

std::string one_line(std::string_view command) {
    std::string out;
    out.reserve(command.size());
    for (const char c : command) {
        if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else {
            out += c;
        }
    }
    return out;
}

std::string middle_cut(std::string text, std::size_t max) {
    if (text.size() <= max) {
        return text;
    }
    max -= std::min(max, kGap.size()); // what was cut once stays as it is
    return std::format("{}{}{}", head_of(text, max - max / 3), kGap, tail_of(text, max / 3));
}

std::size_t command_max(std::string_view tool) {
    return tool.starts_with("bash") ? kCommandMax : kArgsMax; // also one without an exit code
}

std::string
shown_call(std::string_view tool, const std::string& command, const config::Scrubber* known) {
    if (tool == "write" || tool == "edit") {
        boost::system::error_code ec;
        const auto args = boost::json::parse(command, ec);
        const auto* path =
            ec || !args.is_object() ? nullptr : args.get_object().if_contains("path");
        const bool secret = of_env_file(tool, command);
        if (path != nullptr && path->is_string() && (command.size() > kArgsMax || secret)) {
            return middle_cut(one_line(config::scrubbed(path->get_string(), known)), kArgsMax);
        }
        if (secret) { // under another name than `path`
            return "(a .env file: left out, it may hold secrets)";
        }
    }
    return middle_cut(one_line(config::scrubbed(command, known)), command_max(tool));
}

std::uint64_t facts_of(const std::vector<CommandRecord>& calls) {
    std::set<std::uint64_t> facts;
    for (const auto& c : calls) {
        facts.insert(fact_of(c));
    }
    return hash_of(facts);
}

std::string excerpt(std::string_view tool, std::string_view result, const config::Scrubber* known) {
    if (result.size() <= kExcerptMax) {
        return config::scrubbed(result, known);
    }
    const bool end = tool == "bash" || tool == "task";
    // More than is shown, so that a key at its edge reads as one that was taken out; but not all: a
    // result may be hundreds of KB, and this runs at every call.
    constexpr auto kRead = kExcerptMax + config::kLongestSecret;
    const auto text = config::scrubbed(end ? config::last_bytes(result, kRead, known)
                                           : config::first_bytes(result, kRead, known),
                                       known);
    const auto shown = end ? tail_of(text, kExcerptMax) : head_of(text, kExcerptMax);
    return end ? std::format("[lol shortened this copy: the last {} of {} bytes]\n{}",
                             shown.size(),
                             result.size(),
                             shown)
               : std::format("{}\n[lol shortened this copy: the first {} of {} bytes]",
                             shown,
                             shown.size(),
                             result.size());
}

void CommandLog::record(CommandRecord record, const config::Scrubber* known) {
    const auto fact =
        fact_of(record); // of the whole command: what differs in the middle is another
    // By the words, wherever they stand (`git -C dir push`, `bash -c '…'`): one too many costs a
    // look at the forge, one missed tells the judge that nothing was pushed.
    const bool forge = record.tool.starts_with("bash") &&
                       (record.command.contains("gh ") ||
                        (record.command.contains("git") && record.command.contains("push")));
    // No more than the judge is ever shown: a `write` carries a whole file.
    if (of_env_file(record.tool, record.command)) {
        record.output = "[left out: a .env file may hold secrets]";
    }
    record.command = shown_call(record.tool, record.command, known);
    record.at = std::chrono::steady_clock::now();
    std::scoped_lock lock(mu_);
    facts_.insert(fact);
    forge_ = forge_ || forge;
    record.seq = dropped_ + records_.size() + 1;
    records_.push_back(std::move(record));
    if (records_.size() > kRecordsKept) { // a ring: a run of days stays bounded
        records_.pop_front();
        ++dropped_;
    }
}

void CommandLog::begin_request() {
    std::scoped_lock lock(mu_);
    earlier_ = dropped_ + records_.size();
    began_ = epoch_;
    facts_.clear();
}

std::uint64_t CommandLog::began() const {
    std::scoped_lock lock(mu_);
    return began_;
}

std::size_t CommandLog::earlier() const {
    std::scoped_lock lock(mu_);
    return earlier_;
}

CommandLog::Proved CommandLog::prove(const std::string& item, std::uint64_t seq) {
    std::scoped_lock lock(mu_);
    if (seq <= dropped_ || seq > dropped_ + records_.size()) {
        return Proved::not_kept;
    }
    auto call = records_[seq - dropped_ - 1];
    const auto gone = std::erase_if(proofs_, [&](const ProofRecord& p) { return p.item == item; });
    proofs_.push_back({.item = item, .call = std::move(call)});
    return gone > 0 ? Proved::again : Proved::first;
}

std::vector<ProofRecord> CommandLog::proofs() const {
    std::scoped_lock lock(mu_);
    return proofs_;
}

void CommandLog::keep_proofs_of(const std::vector<std::string>& items) {
    std::scoped_lock lock(mu_);
    std::erase_if(proofs_,
                  [&](const ProofRecord& p) { return !std::ranges::contains(items, p.item); });
}

void CommandLog::note_change() {
    std::scoped_lock lock(mu_);
    ++epoch_;
}

std::uint64_t CommandLog::epoch() const {
    std::scoped_lock lock(mu_);
    return epoch_;
}

std::vector<CommandRecord> CommandLog::last(std::size_t n) const {
    std::scoped_lock lock(mu_);
    auto from = records_.size() > n ? records_.size() - n : 0;
    return {records_.begin() + static_cast<std::ptrdiff_t>(from), records_.end()};
}

bool CommandLog::no_browser() const {
    std::scoped_lock lock(mu_);
    for (const auto& record : records_ | std::views::reverse) {
        if (record.tool == "web" && record.command.contains("\"look\"")) {
            return record.exit_code != 0 &&
                   (record.output.contains("npx playwright install") ||
                    record.output.contains("no browser can run on this machine"));
        }
    }
    return false;
}

std::vector<CommandRecord> CommandLog::shown(std::size_t n) const {
    std::scoped_lock lock(mu_);
    // Of the ring: where this request's records start in it.
    const auto earlier = std::min(records_.size(), earlier_ - std::min(earlier_, dropped_));
    std::vector<bool> keep(records_.size(), false);
    auto left = n;
    const auto take = [&](std::size_t from, std::size_t to, bool looked, std::size_t most) {
        for (std::size_t i = to; i-- > from && left > 0 && most > 0;) {
            if (!keep[i] && only_looked(records_[i]) == looked) {
                keep[i] = true;
                --left;
                --most;
            }
        }
    };
    take(earlier, records_.size(), true, n / 4);
    take(earlier, records_.size(), false, n);
    take(earlier, records_.size(), true, n);
    take(0, earlier, false, n);
    take(0, earlier, true, n);
    std::vector<CommandRecord> out;
    for (std::size_t i = 0; i < records_.size(); ++i) {
        if (keep[i]) {
            out.push_back(records_[i]);
            out.back().earlier = i < earlier;
        }
    }
    return out;
}

std::uint64_t CommandLog::facts() const {
    std::scoped_lock lock(mu_);
    return hash_of(facts_);
}

bool CommandLog::reached_forge() const {
    std::scoped_lock lock(mu_);
    return forge_;
}

std::size_t CommandLog::size() const {
    std::scoped_lock lock(mu_);
    return dropped_ + records_.size();
}

std::optional<int> bash_exit_code(std::string_view result) {
    if (!result.starts_with("exit=")) {
        return std::nullopt;
    }
    result.remove_prefix(5);
    int code = 0;
    auto [end, ec] = std::from_chars(result.data(), result.data() + result.size(), code);
    if (ec != std::errc{} || end == result.data()) {
        return std::nullopt;
    }
    return code;
}

} // namespace lol::agent
