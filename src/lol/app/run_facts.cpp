#include "lol/app/run_facts.hpp"

#include "lol/app/tool_facts.hpp"

#include <algorithm>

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

} // namespace

void RunFacts::begin(PlanProgress from) {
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
}

void RunFacts::on_tool_result(std::string_view agent, const provider::ToolResult& result) {
    const std::scoped_lock lock(mutex_);
    const auto node = calls_.extract({std::string{agent}, result.call_id});
    if (node.empty()) {
        return;
    }
    const auto& call = node.mapped();
    commands_ += call.name == "bash" ? 1U : 0U;
    begun_ = begun_ || (agent == "main" && !result.is_error && changes_something(call));
    if (const auto edit = edit_fact(call, result)) {
        note_file_locked(edit->path, call.name == "write");
    }
    if (const auto pr = pr_event(call, result)) {
        note_pr_locked(pr->number, pr->merged);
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
                        std::string_view /*role*/,
                        agent::AgentPhase state,
                        std::string_view /*model*/,
                        const std::vector<std::string>& /*files*/) {
    if (state != agent::AgentPhase::start) { // an Esc cuts calls off: their results never come
        const std::scoped_lock lock(mutex_);
        std::erase_if(calls_, [&](const auto& entry) { return entry.first.first == name; });
    }
}

} // namespace lol::app
