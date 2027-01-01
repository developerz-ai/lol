#include "lol/app/run_facts.hpp"

#include "lol/agent/claims.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/app/command_line.hpp"
#include "lol/app/pr_acts.hpp"
#include "lol/app/toolbox.hpp"
#include "lol/config/project.hpp"
#include "lol/config/scratchpad.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/workers.hpp"

#include <boost/asio/error.hpp>
#include <boost/system/system_error.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <format>
#include <ranges>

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
    return rel.starts_with("tmp/") ||
           (rel.starts_with("../") &&
            (path.starts_with("/tmp/") || path.contains("/scratchpad/"))); // $TMPDIR elsewhere
}

// `/repo/src/a.cpp` → `src/a.cpp`: an agent writes it either way, and it is one file.
std::string as_here(const std::string& path, const fs::path& root) {
    const auto rel = fs::path(path).lexically_normal();
    const auto here = rel.is_absolute() ? rel.lexically_relative(root) : rel;
    return here.empty() || here.native().starts_with("..") ? path : here.generic_string();
}

bool is_document(std::string_view path) {
    return path.ends_with(".html") || path.ends_with(".htm");
}

// One that has an address of its own: no layout or partial, which other pages show.
bool opens_by_name(const std::string& page) {
    static constexpr std::array<std::string_view, 5> kShownInOthers{
        "layouts", "partials", "templates", "includes", "components"};
    return is_document(page) && std::ranges::none_of(fs::path(page), [](const fs::path& part) {
               return part.native().starts_with('_') ||
                      std::ranges::contains(kShownInOthers, part.native());
           });
}

// How a look of the web tool went: `## http://localhost:8000/about.html`, then `title: …`, or
// `error: …`. The paths of the pages that were shown (as they were in the end, behind a redirect),
// and of those that were not.
struct Looked {
    std::vector<std::string> shown{};
    std::vector<std::string> failed{};
};

Looked looked_at(std::string_view result) {
    Looked out;
    std::string_view url;
    for (const auto part : std::views::split(result, '\n')) {
        const std::string_view line(part);
        const bool shown = line.starts_with("title: ");
        if (!url.empty() && (shown || line.starts_with("error: "))) {
            url = url.substr(0, url.find_first_of("?#"));
            const auto host = url.find("://");
            url.remove_prefix(host == url.npos ? 0 : host + 3);
            url.remove_prefix(std::min(url.find('/'), url.size()));
            (shown ? out.shown : out.failed).emplace_back(url);
        }
        url = line.starts_with("## ") ? line.substr(3) : std::string_view{};
    }
    return out;
}

// `cd ../other && gh pr create`: the directory when it may be of another repo, or of a submodule;
// empty in this one. lol's worktrees are of this one.
std::string outside(const std::string& dir, const fs::path& root) {
    if (dir == root) {
        return {};
    }
    const auto top = config::repo_root(dir);
    const bool here =
        dir.starts_with('/') && top && (*top == root || in_repo(top->string(), root).empty());
    return here ? std::string{} : dir;
}

// A small file that a shell runs; empty for a program, or when it is not there.
std::string shell_script(const fs::path& path) {
    constexpr std::size_t kLargest = std::size_t{64} * 1024;
    std::error_code ec;
    if (!fs::is_regular_file(path, ec) || fs::file_size(path, ec) > kLargest || ec) {
        return {};
    }
    auto text = tools::read_file(path, kLargest);
    if (!text || text->contains('\0')) {
        return {};
    }
    const auto first = agent::first_line(*text);
    return !first.starts_with("#!") || first.contains("sh") ? std::move(*text) : std::string{};
}

// The checkout `dir` is in: one of lol's worktrees, or `root`.
std::string tree_of(const std::string& dir, const fs::path& root) {
    constexpr std::string_view kTrees = "/.claude/worktrees/";
    const auto at = dir.rfind(kTrees);
    return at == std::string::npos ? root.string()
                                   : dir.substr(0, dir.find('/', at + kTrees.size()));
}

// The checkouts a call may write to; none when it only reads.
std::set<std::string>
trees_written_by(const provider::ToolCall& call, const std::string& home, const fs::path& root) {
    std::set<std::string> out;
    const auto* const path = call.args.if_contains("path");
    if (only_reads(call)) {
        return out;
    }
    if (call.name == "bash" || call.name == "mcp") {
        out.insert(tree_of(home, root));
        for (const auto& dir : dirs_worked_in(call)) {
            out.insert(tree_of(after_cd(home, dir), root));
        }
    } else if ((call.name == "edit" || call.name == "write") && path != nullptr &&
               path->is_string()) {
        out.insert(tree_of(after_cd(home, std::string_view{path->get_string()}), root));
    }
    return out;
}

// The id a command goes on under in the background, as the bash tool tells it (`… as bg_1 (pgid
// 7)`, `task bg_1 started (pgid 7)`); empty when it has ended.
std::string left_running(std::string_view result) {
    auto text = result.substr(0, result.find(" (pgid "));
    if (text.size() == result.size() || agent::bash_exit_code(result)) {
        return {};
    }
    constexpr std::string_view kStarted = " started";
    text.remove_suffix(text.ends_with(kStarted) ? kStarted.size() : 0);
    return std::string{text.substr(text.rfind(' ') + 1)};
}

Patience from_now(const std::stop_token& stop) {
    return {.until = std::chrono::steady_clock::now() + kLookBound, .stop = stop};
}

// What is not as it was around the check.
Told<CheckList::Since> since_look(TreeReader& reader,
                                  const CheckList::Look& look,
                                  const std::map<fs::path, Told<TreePrint>>& now,
                                  const Patience& patience) {
    if (!look.why.empty() || !look.before || !look.after) {
        return std::unexpected(look.why.empty() ? "its end was not seen" : look.why);
    }
    const TreePrint& found = *look.before;
    const TreePrint& left = *look.after;
    const auto& files = now.at(left.top);
    if (!files) {
        return std::unexpected(files.error());
    }
    auto after = reader.changed(left, *files, patience);
    auto before = found == left ? after : reader.changed(found, *files, patience);
    if (!before || !after) {
        return std::unexpected(before ? after.error() : before.error());
    }
    return CheckList::Since{.before = std::move(*before), .after = std::move(*after)};
}

// `dir` as a reader at the repo's root would write it, empty for the root.
std::string from_root(const std::string& dir, const fs::path& root) {
    auto rel = fs::path(dir).lexically_relative(root).generic_string();
    return rel == "." ? "" : rel.empty() || rel.starts_with("..") ? dir : rel;
}

// check_facts()' `shown`, for a line that begins in `home`.
std::function<std::string(const std::string&)> shown_from(std::string home, fs::path root) {
    return [home = std::move(home), root = std::move(root)](const std::string& dir) {
        return from_root(after_cd(home, dir), root);
    };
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

void RunFacts::begin(PlanProgress from, std::vector<agent::PrEntry> prs, SoFar so_far) {
    ledger_.reset(std::move(prs));
    const std::scoped_lock lock(mutex_);
    plan_ = std::move(from);
    files_ = std::move(so_far.files);
    unseen_pages_.clear();
    earlier_checks_ = std::move(so_far.checks);
    if (so_far.killed) { // it was at work when they were stored: they may have ended since
        std::erase_if(earlier_checks_, was_cut_off);
    }
    shell_prs_.begin(std::move(so_far.other_prs), std::move(so_far.unknown));
    begun_ = false;
    // main has none in flight now; an agent in the background works on into this run.
    std::erase_if(calls_, [](const auto& entry) { return entry.first.first == "main"; });
    checks_ = {};
    start_commit_.clear();
    theirs_.reset();
    stopwatch_ = {};
    trees_.clear();
}

std::vector<FileChange> RunFacts::files() const {
    const std::scoped_lock lock(mutex_);
    return files_;
}

std::vector<std::string> RunFacts::unseen_pages() const {
    auto pages = [this] {
        const std::scoped_lock lock(mutex_);
        return unseen_pages_;
    }();
    std::erase_if(pages, [this](const std::string& page) {
        std::error_code ec;
        return !fs::exists(root_ / page, ec);
    });
    return pages;
}

CheckRows RunFacts::check_rows() const {
    // A try in its scratchpad says nothing of the user's files, and is gone with it: no row, unless
    // nothing else was checked. A red one stays, and so does any in the repo's tmp/ or elsewhere in
    // /tmp: that may be the build of the user's files.
    const auto tries = std::format("cd {}/", config::scratchpads_root().string());
    const auto in_scratch = [&tries](const auto& check) {
        return check.command.starts_with(tries);
    };
    const std::scoped_lock lock(mutex_);
    auto now = checks_locked();
    auto hidden = checks_.hidden();
    if (!std::ranges::all_of(now, in_scratch) || !std::ranges::all_of(hidden, in_scratch)) {
        std::erase_if(now, [&](const auto& check) { return check.exit == 0 && in_scratch(check); });
        std::erase_if(hidden, in_scratch);
    }
    auto earlier = earlier_checks_;
    std::erase_if(earlier, [&](const PastCheck& past) {
        return std::ranges::contains(now, past.command, &CheckList::Check::command) ||
               std::ranges::contains(hidden, past.command, &PastCheck::command);
    });
    for (auto& cut : cut_off_locked(earlier)) {
        std::erase_if(earlier, [&](const PastCheck& past) { return past.command == cut.command; });
        hidden.push_back(std::move(cut));
    }
    return rows_of(now, hidden, earlier);
}

SoFar RunFacts::so_far(SoFar from) const {
    const std::scoped_lock lock(mutex_);
    from.files = files_;
    add_checks(from.checks, checks_.hidden());
    std::vector<PastCheck> known;
    for (auto& check : checks_.checks()) {
        known.push_back({.command = std::move(check.command), .exit = check.exit});
    }
    add_checks(from.checks, std::move(known));
    add_checks(from.checks, cut_off_locked(from.checks));
    from.other_prs = shell_prs_.others();
    from.unknown = shell_prs_.unknown();
    return from;
}

std::vector<OtherPr> RunFacts::other_prs() const {
    const std::scoped_lock lock(mutex_);
    return shell_prs_.others();
}

std::vector<std::string> RunFacts::unknown_prs() const {
    const std::scoped_lock lock(mutex_);
    return shell_prs_.unknown();
}

std::vector<ShellPrs::Question> RunFacts::pr_questions() const {
    const auto own = ledger_.entries();
    const std::scoped_lock lock(mutex_);
    return shell_prs_.questions(own);
}

void RunFacts::user_ran(std::string_view command) {
    if (command.contains("gh ") && command.contains("merge")) {
        const std::scoped_lock lock(mutex_);
        shell_prs_.user_merged();
    }
}

void RunFacts::prs_answered(const ShellPrs::Question& question, std::string_view answer) {
    std::vector<agent::PrEntry> learned;
    {
        const std::scoped_lock lock(mutex_);
        learned = shell_prs_.answered(question, answer);
        for (const auto& pr : learned) {
            if (pr.state == "merged") {
                note_pr_locked(pr.number, true);
            }
        }
    }
    for (const auto& entry : learned) {
        ledger_.upsert(entry);
    }
}

bool RunFacts::is_scratch(const std::string& path) const {
    return scratch(path, in_repo(path, root_));
}

// A picture that is no scratch file is the repo's own: an icon, not what a page looks like.
bool RunFacts::shows_a_page(const provider::ToolCall& call) const {
    if (call.name == "read") {
        const auto path = text_arg(call, "path");
        return is_scratch(path) && std::ranges::contains(std::to_array<std::string_view>(
                                                             {".png", ".jpg", ".jpeg", ".webp"}),
                                                         fs::path(path).extension().string());
    }
    return call.name == "web" ? call.args.contains("look")
                              : call.name == "mcp" && text_arg(call, "tool").contains("screenshot");
}

PlanProgress RunFacts::plan() const {
    const std::scoped_lock lock(mutex_);
    return plan_;
}

std::optional<fs::path> RunFacts::landed_plan() const {
    const std::scoped_lock lock(mutex_);
    return plan_.landed ? std::optional{fs::path{plan_.dir}} : std::nullopt;
}

std::vector<std::string> RunFacts::timings() const {
    const std::scoped_lock lock(mutex_);
    return stopwatch_.rows();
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
    Pending fresh{.call = call,
                  .agent = std::string{agent},
                  .home = home_locked(agent),
                  .started = ++started_,
                  .at = clock_(),
                  .since = std::chrono::system_clock::now()};
    if (fresh.trees = trees_written_by(call, fresh.home, root_); !fresh.trees.empty()) {
        ++writers_;
        meet_locked(fresh);
    }
    calls_.insert_or_assign({std::string{agent}, call.id}, std::move(fresh));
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
        const auto& call = node.mapped().call;
        note_checks_locked(node.mapped(), result);
        note_trees_locked(agent, call, result);
        learned = ledger_facts_locked(node.mapped(), result);
        review_heads_.erase({std::string{agent}, result.call_id});
        note_result_locked(agent, call, result);
        if (auto task = left_running(result.content);
            call.name == "bash" && !task.empty() && over_.erase(task) == 0) {
            left_.insert_or_assign(std::move(task), std::move(node.mapped()));
        }
    }
    for (const auto& entry : learned) {
        ledger_.upsert(entry);
    }
}

std::set<std::string> RunFacts::trees() const {
    const std::scoped_lock lock(mutex_);
    return trees_;
}

void RunFacts::note_trees_locked(std::string_view agent,
                                 const provider::ToolCall& call,
                                 const provider::ToolResult& result) {
    for (auto& path : opened_trees(call)) {
        trees_.insert(std::move(path));
    }
    constexpr std::string_view kTrees = ".claude/worktrees/";
    if (const auto edit = edit_fact(call, result); edit && agent == "main") {
        const std::string_view path = edit->path;
        const auto at = path.find(kTrees);
        const auto end = at == path.npos ? at : path.find('/', at + kTrees.size());
        if (end != path.npos) {
            trees_.emplace(path.substr(at, end - at));
        }
    }
}

void RunFacts::meet_locked(Pending& fresh) {
    const auto meets = [&fresh](Pending& other) {
        if (std::ranges::any_of(other.trees,
                                [&](const std::string& t) { return fresh.trees.contains(t); })) {
            fresh.beside = other.beside = true;
        }
    };
    for (auto& [_, other] : calls_) {
        meets(other);
    }
    for (auto& [_, other] : left_) {
        meets(other);
    }
}

void RunFacts::queued(std::string_view agent, std::string_view name, bool not_begun) {
    constexpr std::string_view kCut = " …"; // a long one is its first words
    if (name.ends_with(kCut)) {
        name.remove_suffix(kCut.size());
    }
    const std::scoped_lock lock(mutex_);
    for (auto& [key, pending] : calls_) {
        if (key.first == agent && text_arg(pending.call, "command").contains(name)) {
            pending.queues = not_begun;
            pending.dequeued = not_begun ? std::nullopt : std::optional{clock_()};
        }
    }
}

void RunFacts::starts(const std::string& agent,
                      const std::string& call,
                      const fs::path& cwd,
                      const std::stop_token& stop) {
    const std::pair key{agent, call};
    provider::ToolCall begun;
    {
        const std::scoped_lock lock(mutex_);
        const auto it = calls_.find(key);
        if (it == calls_.end() || !reader_) {
            return;
        }
        it->second.home = cwd.string();
        begun = it->second.call;
    }
    Scripts scripts;
    for (const auto& path : scripts_run(begun)) {
        if (auto text = shell_script(after_cd(cwd.string(), path)); !text.empty()) {
            scripts.insert_or_assign(path, std::move(text));
        }
    }
    std::map<std::string, CheckList::Look> looks;
    for (const auto& dir : dirs_checked_in(begun, scripts)) {
        looks.try_emplace(dir);
    }
    const auto patience = from_now(stop);
    for (auto& [dir, look] : looks) {
        const auto where = after_cd(cwd.string(), dir);
        if (!where.starts_with('/') || where.find_first_of("$`*") != where.npos) {
            look.why = "it ran in a folder only the shell knows";
        } else if (auto print = reader_->read(where, patience); print) {
            look.before = std::move(*print);
        } else {
            look.why = std::move(print.error());
        }
    }
    const std::scoped_lock lock(mutex_);
    if (const auto it = calls_.find(key); it != calls_.end()) {
        it->second.looks = std::move(looks);
        it->second.scripts = std::move(scripts);
        it->second.at = clock_();
    }
}

void RunFacts::ended(const std::string& agent,
                     const std::string& call,
                     std::string_view result,
                     const std::stop_token& stop) {
    const std::pair key{agent, call};
    std::optional<Pending> pending;
    bool gate = false;
    {
        const std::scoped_lock lock(mutex_);
        if (const auto it = calls_.find(key); it != calls_.end()) {
            pending = it->second;
            pending->as_of = writers_;
            pending->over = clock_();
        }
        gate = gates_.contains(agent);
    }
    if (!pending || !reader_) {
        return;
    }
    if (pending->looks.empty()) {
        // An agent's newest check goes with the PR it opens or reads next, as it stands then.
        if (gate && (pending->call.name == "pr" ||
                     text_arg(pending->call, "command").contains("gh pr create"))) {
            look(stop);
        }
        return;
    }
    if (!agent::bash_exit_code(result)) {
        return; // it goes on in the background: task_ended()
    }
    look_after(*pending, stop);
    const std::scoped_lock lock(mutex_);
    if (const auto it = calls_.find(key); it != calls_.end()) {
        pending->beside = it->second.beside;
        it->second = std::move(*pending);
    }
}

void RunFacts::task_ended(const std::string& task,
                          std::string result,
                          const std::stop_token& stop) {
    std::optional<Pending> pending;
    std::vector<agent::PrEntry> learned;
    {
        const std::scoped_lock lock(mutex_);
        if (const auto it = left_.find(task); it != left_.end()) {
            pending = it->second;
            pending->as_of = ++writers_; // it may have written until now
            pending->over = clock_();
        } else {
            over_.insert(task); // before the call that started it did, or none of this record's
        }
    }
    if (!pending) {
        return;
    }
    if (reader_) {
        look_after(*pending, stop);
    }
    {
        const std::scoped_lock lock(mutex_);
        if (const auto node = left_.extract(task); !node.empty()) {
            const provider::ToolResult ended{.call_id = {}, .content = std::move(result)};
            pending->beside = node.mapped().beside;
            note_checks_locked(*pending, ended);
            learned = prs_acted_locked(*pending, ended);
        }
    }
    for (const auto& entry : learned) {
        ledger_.upsert(entry);
    }
}

void RunFacts::look_after(Pending& pending, const std::stop_token& stop) {
    const auto patience = from_now(stop);
    for (auto& [dir, look] : pending.looks) {
        if (!look.before) {
            continue;
        }
        auto after = reader_->read(after_cd(pending.home, dir), patience);
        auto during = after ? reader_->changed(*look.before, *after, patience)
                            : Told<Files>{std::unexpected(after.error())};
        if (during) {
            look.after = std::move(*after);
            look.during = std::move(*during);
        } else {
            look.why = std::move(during.error());
        }
    }
}

void RunFacts::began_on(std::string commit, std::shared_ptr<const guards::UserWork> theirs) {
    const std::scoped_lock lock(mutex_);
    start_commit_ = std::move(commit);
    theirs_ = std::move(theirs);
}

bool RunFacts::changed_by_run(std::span<const TreePrint> trees, const Patience& patience) const {
    std::string start;
    std::shared_ptr<const guards::UserWork> theirs;
    {
        const std::scoped_lock lock(mutex_);
        start = start_commit_;
        theirs = theirs_;
    }
    if (start.empty() || !theirs || !theirs->incomplete.empty()) {
        return false; // whose a change is, nobody can tell
    }
    return std::ranges::any_of(trees, [&](const TreePrint& found) {
        const auto files = reader_->changed({.top = found.top, .tree = start}, found, patience);
        return files && std::ranges::any_of(*files, [&](const std::string& file) {
                   return theirs->find(file) == nullptr;
               });
    });
}

std::string RunFacts::files_now(const fs::path& cwd,
                                const std::string& since,
                                const std::stop_token& stop) const {
    const auto patience = from_now(stop);
    const auto print = reader_ ? reader_->read(cwd, patience) : Told<TreePrint>{};
    if (!print || print->tree.empty()) {
        return {};
    }
    auto now = std::format("{} {}", print->tree, print->top.string());
    const auto at = since.find(' ');
    if (at == since.npos || since == now || since.substr(at + 1) != print->top.string()) {
        return now;
    }
    // Not each file that differs is one: `lol -p --json > run.jsonl` grows with every step.
    const auto changed =
        reader_->changed({.top = print->top, .tree = since.substr(0, at)}, *print, patience);
    if (!changed) {
        return {};
    }
    return changed->empty() ? since : now;
}

void RunFacts::look(const std::stop_token& stop) {
    std::vector<CheckList::Entry> held;
    std::uint64_t as_of = 0;
    {
        const std::scoped_lock lock(mutex_);
        held = checks_.entries();
        as_of = writers_;
    }
    if (!reader_) {
        return;
    }
    const auto patience = from_now(stop);
    std::map<fs::path, Told<TreePrint>> now; // by checkout
    for (const auto& entry : held) {
        for (const auto& look : entry.ran.looks) {
            if (look.after && !now.contains(look.after->top)) {
                now.emplace(look.after->top, reader_->read(look.after->top, patience));
            }
        }
    }
    for (const auto& entry : held) {
        std::vector<Told<CheckList::Since>> since;
        for (const auto& look : entry.ran.looks) {
            since.push_back(since_look(*reader_, look, now, patience));
        }
        auto standing = standing_of(entry.check, entry.ran, since);
        for (const auto& look : entry.ran.looks) {
            if (look.after && !standing.files.empty()) {
                standing.committed = reader_->committed(look.after->top, standing.files, patience);
                break;
            }
        }
        standing.broken_here = changed_by_run(entry.red_on, patience);
        const std::scoped_lock lock(mutex_);
        checks_.stands(entry, std::move(standing), as_of);
    }
}

boost::asio::awaitable<std::vector<CheckList::Check>>
checks_now(std::shared_ptr<RunFacts> facts, boost::asio::any_io_executor pool) {
    std::stop_token asked;
    auto checks = co_await tools::offload(pool, [&](const std::stop_token& stop) {
        asked = stop;
        facts->look(stop);
        return facts->checks();
    });
    if (asked.stop_requested()) { // offload has used the stop up: whoever asked would go on
        throw boost::system::system_error(boost::asio::error::operation_aborted);
    }
    co_return checks;
}

boost::asio::awaitable<void>
look_at_prs(std::shared_ptr<RunFacts> facts, agent::Shell& shell, fs::path home) {
    const auto questions = facts->pr_questions();
    for (const auto& question : questions) {
        const auto cwd = question.dir.empty() ? home : fs::path{question.dir};
        const auto answer = co_await shell.run(question.command(), cwd);
        if (answer && !answer->truncated) {
            facts->prs_answered(question, answer->output);
        }
    }
}

void RunFacts::note_checks_locked(const Pending& pending, const provider::ToolResult& result) {
    if (pending.call.name != "bash") {
        return;
    }
    const auto line = text_arg(pending.call, "command");
    EndedCall ended{.line = line,
                    .result = result.content,
                    .beside = pending.beside,
                    .shown = shown_from(pending.home, root_)};
    // Its own time: the clock around it runs on while it waits for a heavy slot.
    const auto took = time_of(result.content)
                          .value_or(std::chrono::duration_cast<std::chrono::milliseconds>(
                              pending.over.value_or(clock_()) - pending.at));
    for (const auto& check : check_facts(pending.call, result, ended.shown, pending.scripts)) {
        CheckList::Ran ran{.line = line,
                           .started = pending.started,
                           .took = took,
                           .beside = pending.beside,
                           .as_of = pending.as_of,
                           .call = {.agent = pending.agent, .id = pending.call.id}};
        for (const auto& dir : check.dirs) {
            if (const auto look = pending.looks.find(dir); look != pending.looks.end()) {
                ran.looks.push_back(look->second);
            }
        }
        ended.check = true;
        if (checks_.ran(check, std::move(ran)) && check.exit) {
            gates_.insert_or_assign(pending.agent, checks_.checks().back().command);
        }
    }
    if (const auto other = other_run(pending.call, result, ended.shown, pending.scripts)) {
        checks_.other(*other, pending.started);
    }
    stopwatch_.ended(ended);
}

// Where `agent` works: its worktree, or the checkout.
std::string RunFacts::home_locked(std::string_view agent) const {
    const auto it = homes_.find(agent);
    return it == homes_.end() ? root_.string() : it->second;
}

std::vector<CheckList::Check> RunFacts::checks() const {
    const std::scoped_lock lock(mutex_);
    return checks_locked();
}

std::vector<PastCheck> RunFacts::cut_off_locked(std::span<const PastCheck> known) const {
    std::vector<PastCheck> out;
    for (const auto& [key, pending] : calls_) {
        if (key.first != "main") {
            continue;
        }
        const auto after = std::chrono::duration_cast<std::chrono::milliseconds>(
            clock_() - pending.dequeued.value_or(pending.at));
        // As if it had passed: which of them it was at, nobody knows.
        for (const auto& check : check_facts(pending.call,
                                             {.call_id = {}, .content = "exit=0"},
                                             shown_from(pending.home, root_),
                                             pending.scripts)) {
            if (std::ranges::none_of(known, [&check](const PastCheck& past) {
                    return past.command == check.command && past.exit > 0;
                })) {
                out.push_back(cut_off(check.command, after));
                if (pending.queues) {
                    out.back().hidden_by = "never began: it waited for a heavy slot";
                }
            }
        }
    }
    return out;
}

std::vector<CheckList::Check> RunFacts::checks_locked() const {
    auto out = checks_.checks();
    for (auto& check : out) {
        if (check.standing.still == Still::holds && check.as_of != writers_) {
            check.standing = {.why = "lol did not look at the files again"};
        }
    }
    return out;
}

void RunFacts::note_result_locked(std::string_view agent,
                                  const provider::ToolCall& call,
                                  const provider::ToolResult& result) {
    commands_ += call.name == "bash" ? 1U : 0U;
    begun_ = begun_ || (agent == "main" && !result.is_error && changes_something(call));
    for (const auto& edit : edited_files(call, result)) {
        note_file_locked(edit.path, call.name == "write");
        if (is_scratch(edit.path)) {
            continue;
        }
        auto path = as_here(edit.path, root_);
        add_files(files_, {{.path = path, .added = edit.added, .removed = edit.removed}});
        stopwatch_.edited();
        if (on_a_page(path) && !std::ranges::contains(unseen_pages_, path)) {
            unseen_pages_.push_back(std::move(path));
        }
    }
    if (!result.is_error && shows_a_page(call)) {
        const auto [shown, failed] = call.name == "web" ? looked_at(result.content) : Looked{};
        // Which files a route shows, or a screenshot, nobody can tell: it counts for all of them.
        const bool all = !std::ranges::all_of(shown, is_document) || shown.empty();
        const auto pages = unseen_pages_;
        std::erase_if(unseen_pages_, [&](const std::string& page) {
            const auto is_at = [&, at = "/" + page](const std::string& path) {
                // The page at that very address, or else what a server may show there.
                return is_document(path) && (std::ranges::contains(pages, path.substr(1))
                                                 ? path == at
                                                 : path.ends_with(at) || at.ends_with(path));
            };
            return !opens_by_name(page) || std::ranges::any_of(shown, is_at) ||
                   (all && std::ranges::none_of(failed, is_at));
        });
    }
}

// The agent's newest check goes with the PR it opens or reads next, but not when files changed
// since. Where nobody could look it does: its own row says what is not known.
agent::PrEntry RunFacts::with_gate_locked(std::string_view agent, agent::PrEntry entry) {
    if (const auto gate = gates_.find(agent); gate != gates_.end()) {
        for (const auto& check : checks_locked()) {
            if (check.command == gate->second && check.standing.files.empty()) {
                entry.gate_cmd = check.command;
                entry.gate_exit = check.exit;
            }
        }
        gates_.erase(gate);
    }
    return entry;
}

// The checkout of another repo that a call went to: the `cd` of its line, its `dir`. Empty: an
// agent's own directory, which is of this repo.
std::string RunFacts::elsewhere_locked(const Pending& pending, std::string_view to) const {
    const auto dir = after_cd(pending.home, to);
    return dir == home_locked(pending.agent) ? std::string{} : outside(dir, root_);
}

// The run's own PRs that a finished call opened or merged.
std::vector<agent::PrEntry> RunFacts::prs_acted_locked(const Pending& pending,
                                                       const provider::ToolResult& result) {
    std::vector<agent::PrEntry> out;
    const auto now = std::chrono::system_clock::now();
    for (auto& act : pr_acts(pending.call, result)) {
        const bool merged = act.did == PrAct::Did::merged;
        const auto elsewhere = elsewhere_locked(pending, act.dir);
        auto entry = shell_prs_.note(std::move(act), elsewhere, pending.since, now);
        if (!entry) {
            continue;
        }
        if (merged) {
            entry->merged_at = now_iso();
        } else {
            entry = with_gate_locked(pending.agent, std::move(*entry));
            entry->by = pending.agent;
        }
        note_pr_locked(entry->number, merged);
        out.push_back(std::move(*entry));
    }
    return out;
}

std::vector<agent::PrEntry> RunFacts::ledger_facts_locked(const Pending& pending,
                                                          const provider::ToolResult& result) {
    const auto& call = pending.call;
    const auto& agent = pending.agent;
    const std::string_view said = result.content;
    auto out = prs_acted_locked(pending, result);
    if (result.is_error) {
        return out;
    }
    if (call.name == "pr") {
        // A look at a PR is no claim to it: only one this run opened or merged is updated.
        auto entry = agent::pr_entry_of_status(said);
        if (entry && !elsewhere_locked(pending, text_arg(call, "dir")).empty()) {
            shell_prs_.read({.repo = pull_url(entry->url).repo, // its number is another PR's here
                             .number = entry->number,
                             .state = entry->state,
                             .url = entry->url});
        } else if (entry && ledger_.find(entry->number)) {
            if (entry->state == "merged") {
                note_pr_locked(entry->number, true);
            }
            out.push_back(with_gate_locked(agent, std::move(*entry)));
        }
    } else if (call.name == "task" && text_arg(call, "role") == "review") {
        const auto brief = text_arg(call, "prompt");
        Review review{
            .pr = pr_named(brief), .head_sha = sha_in(brief), .model = text_arg(call, "model")};
        if (const auto at = review_heads_.find({agent, call.id});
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
    if (!agent::report_mail(text)) {
        return; // a word from the middle of a review is not the review
    }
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
                        const std::vector<std::string>& files) {
    const std::scoped_lock lock(mutex_);
    if (role == "review") {
        models_.insert_or_assign(std::string(name), std::string(model));
    }
    if (state == agent::AgentPhase::failed) { // a review that never ended proves nothing
        reviews_.erase(std::string(name));
    }
    homes_[std::string{name}] = // a worker in a worktree claims its files there, or all of it
        tree_of(after_cd(root_.string(), files.empty() ? "" : files.front()), root_);
    if (state != agent::AgentPhase::start) { // an Esc cuts calls off: their results never come
        std::erase_if(calls_, [&](const auto& entry) { return entry.first.first == name; });
    }
}

} // namespace lol::app
