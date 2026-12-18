#include "lol/app/run_facts.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/app/tool_facts.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <format>

namespace lol::app {

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kPlans = "docs/plans/";

// `path` as the checkout that will build the plan has it: a worktree's own prefix goes.
std::string in_repo(const std::string& path, const fs::path& root) {
    auto rel = fs::path(path).lexically_normal();
    if (rel.is_absolute()) {
        rel = rel.lexically_relative(root);
    }
    auto text = rel.generic_string();
    constexpr std::string_view kWorktrees = ".claude/worktrees/";
    if (text.starts_with(kWorktrees)) {
        const auto name_end = text.find('/', kWorktrees.size());
        text = name_end == std::string::npos ? std::string{} : text.substr(name_end + 1);
    } else if (text.starts_with("../")) { // a checkout beside this one
        if (const auto docs = text.find("/docs/"); docs != std::string::npos) {
            text = text.substr(docs + 1);
        }
    }
    return text;
}

// Empty for docs/plans/README.md, which lists plans and is none.
std::string plan_dir(const std::string& path) {
    const auto dir = fs::path(path).parent_path().generic_string();
    return dir.size() > kPlans.size() ? dir : std::string{};
}

bool scratch(const std::string& path, const std::string& rel) {
    return rel.starts_with("tmp/") || (rel.starts_with("../") && path.starts_with("/tmp/"));
}

std::string text_arg(const provider::ToolCall& call, std::string_view key) {
    const auto* v = call.args.if_contains(key);
    return v != nullptr && v->is_string() ? std::string(v->get_string()) : std::string{};
}

int leading_number(std::string_view text) {
    int n = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
    return ec == std::errc{} && end != text.data() ? n : 0;
}

// The number right after the first `label` in `text`.
int number_after(std::string_view text, std::string_view label) {
    const auto at = text.find(label);
    return at == std::string_view::npos ? 0 : leading_number(text.substr(at + label.size()));
}

std::string lowered(std::string_view text) {
    std::string out(text);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

// The first hex word of 7 to 64 characters: a commit the brief names.
std::string sha_in(std::string_view text) {
    std::size_t i = 0;
    while (i < text.size()) {
        const auto is_hex = [&](std::size_t k) {
            return std::isxdigit(static_cast<unsigned char>(text[k])) != 0;
        };
        if (!is_hex(i) || (i > 0 && std::isalnum(static_cast<unsigned char>(text[i - 1])) != 0)) {
            ++i;
            continue;
        }
        auto j = i;
        bool letter = false;
        while (j < text.size() && is_hex(j)) {
            letter = letter || std::isalpha(static_cast<unsigned char>(text[j])) != 0;
            ++j;
        }
        const bool word_end =
            j == text.size() || std::isalnum(static_cast<unsigned char>(text[j])) == 0;
        if (word_end && letter && j - i >= 7 && j - i <= 64) {
            return lowered(text.substr(i, j - i));
        }
        i = j;
    }
    return {};
}

std::string now_iso() {
    return std::format("{:%FT%TZ}",
                       std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
}

// `agent explore:1 · 12 tok · 3s\n…` → `explore:1`.
std::string_view reporter(std::string_view report) {
    if (!report.starts_with("agent ")) {
        return {};
    }
    report.remove_prefix(6);
    return report.substr(0, report.find(' '));
}

} // namespace

ReviewCount review_count(std::string_view report) {
    const auto text = lowered(report);
    // The last count wins: a report ends with its tally.
    const auto last_number = [&text](std::string_view label) -> std::optional<int> {
        const auto at = text.rfind(label);
        if (at == std::string::npos) {
            return std::nullopt;
        }
        auto rest = std::string_view(text).substr(at + label.size());
        rest.remove_prefix(std::min(rest.size(), rest.find_first_not_of(" :=*")));
        const auto* begin = rest.data();
        int n = 0;
        const auto [end, ec] = std::from_chars(begin, rest.data() + rest.size(), n);
        if (ec == std::errc{} && end != begin) {
            return n;
        }
        return rest.starts_with("none") || rest.starts_with("no") ? std::optional{0} : std::nullopt;
    };
    auto findings = last_number("findings");
    if (!findings) { // `3 findings`
        const auto at = text.rfind(" findings");
        if (at != std::string::npos) {
            const auto start = text.find_last_not_of("0123456789", at - 1);
            const auto digits = text.substr(start + 1, at - start - 1);
            findings = digits.empty() ? std::nullopt : std::optional{leading_number(digits)};
        }
    }
    if (!findings && text.contains("no findings")) {
        findings = 0;
    }
    auto open = last_number("open");
    ReviewCount out;
    out.findings = findings.value_or(1);
    out.open = open.value_or(findings ? *findings : 1);
    return out;
}

int pr_named(std::string_view brief) {
    for (const std::string_view label : {"PR #", "pr #", "PR ", "pull/", "#"}) {
        for (auto at = brief.find(label); at != std::string_view::npos;
             at = brief.find(label, at + 1)) {
            if (const int n = leading_number(brief.substr(at + label.size())); n > 0) {
                return n;
            }
        }
    }
    return 0;
}

void RunFacts::begin(PlanProgress from, std::vector<agent::PrEntry> prs) {
    ledger_.reset(std::move(prs));
    const std::scoped_lock lock(mutex_);
    plan_ = std::move(from);
    begun_ = false;
    // main has none in flight now; an agent in the background works on into this run.
    std::erase_if(calls_, [](const auto& entry) { return entry.first.first == "main"; });
}

PlanProgress RunFacts::plan() const {
    const std::scoped_lock lock(mutex_);
    return plan_;
}

std::optional<fs::path> RunFacts::landed_plan() const {
    const std::scoped_lock lock(mutex_);
    return plan_.landed ? std::optional{fs::path{plan_.dir}} : std::nullopt;
}

std::size_t RunFacts::commands() const {
    const std::scoped_lock lock(mutex_);
    return commands_;
}

void RunFacts::plan_landed() {
    const std::scoped_lock lock(mutex_);
    plan_.landed = !plan_.dir.empty();
}

bool RunFacts::hand_over() {
    const std::scoped_lock lock(mutex_);
    return plan_.landed && !plan_.built && !std::exchange(plan_.handed_over, true);
}

bool RunFacts::work_begun() const {
    const std::scoped_lock lock(mutex_);
    return begun_;
}

void RunFacts::on_tool(std::string_view agent, const provider::ToolCall& call) {
    const std::scoped_lock lock(mutex_);
    calls_.insert_or_assign({std::string{agent}, call.id}, call);
    // A review whose brief names no sha inspects the head the PR has now, not the one it has
    // when the report comes: a push meanwhile makes it a review of an older head.
    if (call.name == "task" && text_arg(call, "role") == "review") {
        const auto brief = text_arg(call, "prompt");
        if (const auto pr = pr_named(brief); pr != 0 && sha_in(brief).empty()) {
            const auto known = ledger_.find(pr);
            review_heads_.insert_or_assign({std::string{agent}, call.id},
                                           known ? known->head_sha : std::string{});
        }
    }
}

void RunFacts::on_tool_result(std::string_view agent, const provider::ToolResult& result) {
    std::vector<agent::PrEntry> learned;
    {
        const std::scoped_lock lock(mutex_);
        auto node = calls_.extract({std::string{agent}, result.call_id});
        if (node.empty()) {
            return;
        }
        learned = ledger_facts_locked(agent, node.mapped(), result);
        review_heads_.erase({std::string{agent}, result.call_id});
        note_result_locked(agent, node.mapped(), result);
    }
    for (const auto& entry : learned) {
        ledger_.upsert(entry);
    }
}

void RunFacts::note_result_locked(std::string_view agent,
                                  const provider::ToolCall& call,
                                  const provider::ToolResult& result) {
    commands_ += call.name == "bash" ? 1U : 0U;
    begun_ = begun_ || (agent == "main" && !result.is_error && changes_something(call));
    if (const auto edit = edit_fact(call, result)) {
        note_file_locked(edit->path, call.name == "write");
    }
    if (const auto pr = pr_event(call, result)) {
        note_pr_locked(pr->number, pr->merged);
    }
}

std::vector<agent::PrEntry> RunFacts::ledger_facts_locked(std::string_view agent,
                                                          const provider::ToolCall& call,
                                                          const provider::ToolResult& result) {
    std::vector<agent::PrEntry> out;
    if (result.is_error) {
        return out;
    }
    const std::string_view said = result.content;
    if (call.name == "bash") {
        if (check_fact(call, result)) {
            if (const auto exit = agent::bash_exit_code(said)) {
                gates_[std::string(agent)] = {
                    .cmd = std::string(agent::first_line(text_arg(call, "command"), 200)),
                    .exit = *exit,
                    .fresh = true};
            }
        }
    }
    // The agent's newest check goes with the PR it opens or reads next.
    const auto with_gate = [&](agent::PrEntry entry) {
        if (const auto it = gates_.find(agent); it != gates_.end() && it->second.fresh) {
            entry.gate_cmd = it->second.cmd;
            entry.gate_exit = it->second.exit;
            it->second.fresh = false;
        }
        return entry;
    };
    if (call.name == "pr_write" && said.starts_with("created PR #")) {
        out.push_back(with_gate({.number = number_after(said, "PR #"),
                                 .base = text_arg(call, "base"),
                                 .state = "open"}));
    } else if (call.name == "pr_write" && said.starts_with("PR #") &&
               agent::first_line(said).contains(" merged: ")) {
        const auto line = agent::first_line(said);
        const auto head = line.find("(head ");
        out.push_back({.number = number_after(said, "PR #"),
                       .head_sha = head == std::string_view::npos
                                       ? std::string{}
                                       : std::string(line.substr(
                                             head + 6, line.find(' ', head + 6) - head - 6)),
                       .state = "merged",
                       .merged_at = now_iso()});
    } else if (call.name == "pr") {
        // A look at a PR is no claim to it: only one this run opened or merged is updated.
        if (auto entry = agent::pr_entry_of_status(said); entry && ledger_.find(entry->number)) {
            out.push_back(with_gate(std::move(*entry)));
        }
    } else if (const auto pr = pr_event(call, result); pr && pr->number > 0) {
        out.push_back(
            pr->merged
                ? agent::PrEntry{.number = pr->number, .state = "merged", .merged_at = now_iso()}
                : with_gate({.number = pr->number, .state = "open"}));
    } else if (call.name == "task" && text_arg(call, "role") == "review") {
        const auto brief = text_arg(call, "prompt");
        Review review{
            .pr = pr_named(brief), .head_sha = sha_in(brief), .model = text_arg(call, "model")};
        if (const auto at = review_heads_.find({std::string{agent}, call.id});
            review.head_sha.empty() && at != review_heads_.end()) {
            review.head_sha = at->second; // empty when the PR's head was not known yet
        }
        if (review.pr == 0) {
            return out;
        }
        const auto name = reporter(said);
        if (said.starts_with("started agent ")) { // its report comes as mail
            auto rest = said.substr(14);
            reviews_[std::string(rest.substr(0, rest.find(' ')))] = std::move(review);
            return out;
        }
        if (const auto m = models_.find(name); review.model.empty() && m != models_.end()) {
            review.model = m->second;
        }
        if (auto entry = reviewed(review, said)) {
            out.push_back(std::move(*entry));
        }
    }
    return out;
}

std::optional<agent::PrEntry> RunFacts::reviewed(const Review& review,
                                                 std::string_view report) const {
    // The head it was asked to inspect, or unknown: never the head the PR has once it ends.
    const auto count = review_count(report);
    return agent::PrEntry{.number = review.pr,
                          .reviews = {{.head_sha = review.head_sha,
                                       .reviewer_model = review.model,
                                       .findings = count.findings,
                                       .open = count.open}}};
}

void RunFacts::on_mail(std::string_view from, std::string_view /*to*/, std::string_view text) {
    std::optional<agent::PrEntry> entry;
    {
        const std::scoped_lock lock(mutex_);
        const auto it = reviews_.find(from);
        if (it == reviews_.end()) {
            return;
        }
        auto node = reviews_.extract(it);
        auto& review = node.mapped();
        if (const auto m = models_.find(from); review.model.empty() && m != models_.end()) {
            review.model = m->second;
        }
        entry = reviewed(review, text);
    }
    if (entry) {
        ledger_.upsert(*entry);
    }
}

void RunFacts::note_file_locked(const std::string& path, bool written) {
    const auto rel = in_repo(path, root_);
    if (scratch(path, rel) || plan_.built) {
        return;
    }
    if (rel.starts_with(kPlans)) {
        // An edit, or a new status.yml, keeps a plan true that was there before: no planning.
        const auto dir = plan_dir(rel);
        const bool first = plan_.dir.empty() || plan_.dir.starts_with(dir + '/');
        if (written && !dir.empty() && first && !rel.ends_with("/status.yml")) {
            plan_.dir = dir; // slices/01.md may come before overview.md
        }
    } else if (!rel.starts_with(plan_.dir.empty() ? "docs/idea/" : "docs/")) {
        plan_.built = true; // a plan's PR may bring other docs with it
    }
}

void RunFacts::note_pr_locked(int number, bool merged) {
    if (number == 0 || plan_.dir.empty()) { // a merge that names no PR may be another branch's
        return;
    }
    if (!merged) {
        if (!plan_.built && !plan_.landed && !std::ranges::contains(plan_.open_prs, number)) {
            plan_.open_prs.push_back(number);
        }
    } else if (std::erase(plan_.open_prs, number) > 0) {
        plan_.merged_prs.push_back(number);
        plan_.landed = plan_.landed || plan_.open_prs.empty();
    }
}

void RunFacts::on_agent(std::string_view name,
                        std::string_view role,
                        agent::AgentPhase state,
                        std::string_view model,
                        const std::vector<std::string>& /*files*/) {
    const std::scoped_lock lock(mutex_);
    if (role == "review") {
        models_.insert_or_assign(std::string(name), std::string(model));
    }
    if (state == agent::AgentPhase::failed) { // a review that never ended proves nothing
        reviews_.erase(std::string(name));
    }
    if (state != agent::AgentPhase::start) { // an Esc cuts calls off: their results never come
        std::erase_if(calls_, [&](const auto& entry) { return entry.first.first == name; });
    }
}

} // namespace lol::app
