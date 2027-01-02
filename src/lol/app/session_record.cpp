#include "lol/agent/history.hpp"
#include "lol/app/bug_report.hpp"
#include "lol/app/log.hpp"
#include "lol/app/plan_status.hpp"
#include "lol/app/session.hpp"
#include "lol/app/stored_history.hpp"
#include "lol/config/host_order.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/places.hpp"
#include "lol/store/sessions.hpp"
#include "lol/store/typed.hpp"
#include "lol/store/usage.hpp"
#include "lol/tools/todo_list.hpp"
#include "lol/tools/workers.hpp"

#include <boost/asio/post.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <format>
#include <iterator>
#include <stop_token>
#include <utility>

namespace lol::app {

namespace fs = std::filesystem;
namespace asio = boost::asio;

namespace {

constexpr std::size_t kOtherGoalShown = 80; // of what another lol here works on
// A longer line is a file, not something to send again: its session has it.
constexpr std::size_t kTypedKept = std::size_t{256} << 10U;
// Of what lol.db does not take. A reply after these is added to an earlier one of its model.
constexpr std::size_t kUsedKept = 10'000;
constexpr std::size_t kGoneShown = 5; // sessions of a directory that is gone

Ledger::Totals sum_of(const std::vector<store::UsageTotal>& bill) {
    Ledger::Totals all;
    for (const auto& used : bill) {
        all = all + Ledger::Totals{.tokens = used.tokens.in + used.tokens.out + used.tokens.cached,
                                   .cost_usd = used.cost_usd};
    }
    return all;
}

// A line for each, with what goes on with it here.
std::string by_number(std::span<const store::Session> sessions) {
    std::string out;
    for (const auto& s : sessions) {
        out += std::format("\n  lol --resume={}{}  {}  {}",
                           cli::kSessionId,
                           s.id,
                           s.scope,
                           s.title.empty() ? s.model : s.title);
    }
    return out;
}

} // namespace

std::expected<std::vector<store::Session>, Error> Session::recent() {
    const std::scoped_lock lock(db_mutex_);
    auto listed =
        store::sessions::latest(*db_, store::scope_of(cwd_.string(), repo_root_.string()));
    if (!listed) {
        return std::unexpected(setup_error(listed.error().message, listed.error().fix));
    }
    return std::move(*listed);
}

std::expected<store::Session, Error> Session::choose_resumed() {
    if (launch_.resume_id) {
        const std::scoped_lock lock(db_mutex_);
        auto named = store::sessions::get(*db_, *launch_.resume_id);
        if (!named) {
            return std::unexpected(setup_error(named.error().message, named.error().fix));
        }
        return std::move(*named);
    }
    if (const std::string_view asked = launch_.run.resume; asked.starts_with(cli::kSessionId)) {
        const auto digits = asked.substr(cli::kSessionId.size());
        std::int64_t id = 0; // stays 0, which no session has, when it is no number
        (void)std::from_chars(digits.data(), digits.data() + digits.size(), id);
        const std::scoped_lock lock(db_mutex_);
        auto named = store::sessions::get(*db_, id);
        if (!named) {
            return std::unexpected(
                setup_error(named.error().message, "the sessions kept here: lol -r"));
        }
        // Typed or printed, not picked from this project's list: it may be any session there is.
        if (const auto parent = named->parent_id) {
            return std::unexpected(setup_error(
                std::format("session {} is a subagent's", id),
                std::format(
                    "resume the one it worked for: lol --resume={}{}", cli::kSessionId, *parent)));
        }
        if (named->scope != store::scope_of(cwd_.string(), repo_root_.string()) &&
            !store::places::gone(named->scope)) {
            return std::unexpected(setup_error(std::format("session {} is of another project", id),
                                               "run it there: cd " + named->scope));
        }
        return std::move(*named);
    }
    auto listed = this->recent();
    if (!listed) {
        return std::unexpected(std::move(listed.error()));
    }
    auto& recent = *listed;
    if (recent.empty()) {
        return std::unexpected(
            setup_error("no session to resume here" + of_gone_dirs(), "start one: lol"));
    }
    std::size_t index = 0;
    if (launch_.run.resume == "pick") {
        if (recent.size() > 1 && launch_.pick) {
            // Not under db_mutex_: the user may take minutes, and MCP servers record there.
            auto picked = launch_.pick(recent);
            if (!picked) {
                return std::unexpected(std::move(picked.error()));
            }
            index = *picked;
        } else if (recent.size() > 1) {
            // No terminal to ask on: name the choices instead of guessing one.
            std::string listing;
            for (std::size_t i = 0; i < recent.size(); ++i) {
                const auto& r = recent[i];
                listing += std::format("\n  {}  {}", i + 1, r.title.empty() ? r.model : r.title);
            }
            return std::unexpected(
                setup_error(std::format("{} sessions here:{}", recent.size(), listing),
                            "pick one: lol -r <n>"));
        }
    } else if (launch_.run.resume == "last") {
        // Not one another window works in: `lol -c` there takes the next newest.
        index = first_not_held(recent);
    } else {
        const auto& n = launch_.run.resume;
        std::size_t wanted = 0;
        const auto [end, ec] = std::from_chars(n.data(), n.data() + n.size(), wanted);
        index = ec == std::errc{} && end == n.data() + n.size() && wanted > 0 ? wanted - 1
                                                                              : recent.size();
    }
    if (index >= recent.size()) {
        return std::unexpected(
            setup_error(std::format("no session {} here ({} kept)", index + 1, recent.size()),
                        "pick one: lol -r <n>"));
    }
    return std::move(recent[index]);
}

std::string Session::current_branch() {
    if (repo_root_.empty()) {
        return {};
    }
    if (auto read = head_branch(repo_root_)) {
        return std::move(*read);
    }
    const std::vector<std::string> argv{"git", "branch", "--show-current"};
    const auto ran = run_command(argv, cwd_, probe_limit(), harness_owner());
    if (!ran || ran->exit != 0) {
        return {};
    }
    auto name = ran->out;
    while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) {
        name.pop_back();
    }
    return name; // empty when detached
}

void Session::tell_of_others() {
    std::vector<store::Session> live;
    {
        const std::scoped_lock lock(db_mutex_);
        auto held = store::sessions::held(*db_, paths_.locks());
        if (!held) {
            log::warn("other lols here: {}", held.error().message);
            return;
        }
        live = std::move(*held);
    }
    const bool later = !std::exchange(looked_for_others_, true);
    const auto here = store::scope_of(cwd_.string(), repo_root_.string());
    for (const auto& other : live) {
        if (other.id == session_id_ || other.scope != here || other.status != "active" ||
            told_of_.contains(other.id)) {
            continue;
        }
        const auto work = work_state_from(other.run_json);
        if (!work.run && work.message.empty()) {
            continue; // open, and nothing asked of it
        }
        told_of_.insert(other.id);
        // For the user alone: what the other works on may be nothing for this one's provider.
        const auto title = agent::first_line(!other.title.empty() ? other.title
                                             : work.run           ? work.run->goal
                                                                  : work.message,
                                             kOtherGoalShown);
        main_tools_.toolbox->reminders("main")->push(
            later ? std::format(
                        "Another lol is at work in this checkout (session {}). What changes here "
                        "besides your own edits is its work. Before your first change, make a "
                        "worktree of your own (`git worktree add .claude/worktrees/<name> -b "
                        "<branch>`) and work there; never switch the branch here.",
                        other.id)
                  : std::format(
                        "Another lol began to work in this checkout (session {}). Files that "
                        "change from now on may be its work: commit only what you wrote, by path "
                        "(no `git add -A`, no `git commit -a`), and never switch the branch, stash "
                        "or restore here.",
                        other.id));
        // A hint for the person there: a program behind LOL_LINK has no use for it.
        fanout_.notice_except(
            launch_.link,
            std::format("another lol works in this checkout (session {}: \"{}\"): `lol -w <name>` "
                        "keeps two runs apart",
                        other.id,
                        title));
    }
}

std::size_t Session::first_not_held(std::span<const store::Session> recent) {
    const auto it = std::ranges::find_if(
        recent, [&](const store::Session& s) { return !open_elsewhere(s.id); });
    return it == recent.end() ? 0 : static_cast<std::size_t>(it - recent.begin());
}

bool Session::listed_no_more(const std::string& model) {
    const auto ref = split_ref(model);
    if (!ref) {
        return false;
    }
    // A provider without a list, or one that did not answer, says nothing against it.
    const auto listing = models_->list(ref->provider);
    const auto it =
        std::ranges::find(listing.providers, ref->provider, &config::CatalogProvider::name);
    return it != listing.providers.end() && !it->models.empty() &&
           std::ranges::none_of(
               it->models, [&, id = config::listed_id(ref->model)](const config::CatalogModel& m) {
                   return m.id == ref->model || m.id == id;
               });
}

std::optional<fs::path> Session::inside_repo(const fs::path& dir) const {
    if (repo_root_.empty()) {
        return std::nullopt;
    }
    // Where it leads now, not what it was called: a directory that became a link to another
    // checkout is not this repo's.
    std::error_code ec;
    auto real = fs::canonical(dir, ec);
    if (ec || !fs::is_directory(real, ec)) {
        return std::nullopt;
    }
    const auto root = fs::canonical(repo_root_, ec);
    if (ec) {
        return std::nullopt;
    }
    const auto rel = real.lexically_relative(root);
    if (rel.empty() || *rel.begin() == "..") {
        return std::nullopt;
    }
    // A checkout of its own inside it (a clone, a submodule) is another repository.
    for (auto at = real; at != root && at.has_relative_path(); at = at.parent_path()) {
        if (fs::exists(at / ".git", ec)) {
            return std::nullopt;
        }
    }
    return real;
}

void Session::follow_session_cwd(const store::Session& row) {
    const fs::path was{row.cwd};
    if (row.cwd.empty() || was == cwd_) {
        return;
    }
    if (const auto real = inside_repo(was)) {
        cwd_ = *real;
        // The first probe looked at the caller's directory: the tree and counts are of this one.
        repo_probe_.environment = start(agent::probe_environment(*probe_shell_, cwd_, {}, {}));
        return;
    }
    cwd_moved_ = std::format("The working directory was {}, and is {} now: a path in the "
                             "conversation above, relative or not, was one of the old place.",
                             was.string(),
                             cwd_.string());
}

std::expected<void, Error> Session::open_record() {
    const bool resuming = this->resuming();
    const auto branch = current_branch(); // before the lock: a git call
    const std::scoped_lock lock(db_mutex_);
    const auto locks_dir = paths_.locks();
    const auto look_back = [&](const store::Session& before) {
        if (app::stopped_unexpectedly(before, locks_dir)) {
            cut_off_ = std::format(
                "cut-off:{}:{}", before.id, before.updated_at.time_since_epoch().count());
        }
    };
    if (!resuming) {
        const auto previous =
            store::sessions::latest(*db_, store::scope_of(cwd_.string(), repo_root_.string()), 1);
        if (previous && !previous->empty()) { // an unreadable lol.db fails create() below
            look_back(previous->front());
        }
        auto created = store::sessions::create(*db_,
                                               store::NewSession{.parent_id = std::nullopt,
                                                                 .cwd = cwd_.string(),
                                                                 .repo_root = repo_root_.string(),
                                                                 .branch = branch,
                                                                 .title = {},
                                                                 .model = main_model_,
                                                                 .models_json = "[]"},
                                               std::chrono::system_clock::now(),
                                               locks_dir);
        if (!created) {
            return std::unexpected(setup_error(created.error().message, created.error().fix));
        }
        session_id_ = created->id;
        if (auto mine = std::move(created->lock)) {
            lock_.emplace(std::move(*mine));
        }
        note_place();
        return {};
    }
    // Resuming, before this lol holds its lock.
    if (const auto before = store::sessions::get(*db_, session_id_)) {
        look_back(*before);
    }
    auto held = store::SessionLock::acquire(locks_dir, session_id_);
    if (!held) {
        return std::unexpected(setup_error(held.error().message, held.error().fix));
    }
    lock_.emplace(std::move(*held));
    // Under the lock: retention may have deleted the session between the listing and the lock,
    // and the previous holder may have saved more turns before it let go.
    auto still = store::sessions::get(*db_, session_id_);
    if (!still) {
        lock_.reset();
        return std::unexpected(setup_error(still.error().message, "start one: lol"));
    }
    // Asked for by its number, and where it ran is gone: it is this directory's from now on.
    if (const auto here = store::scope_of(cwd_.string(), repo_root_.string());
        still->scope != here && store::places::gone(still->scope)) {
        if (auto moved = store::places::move_session(
                *db_, session_id_, here, repo_root_.string(), typed_repo_);
            !moved) {
            log::warn("session place: {}", moved.error().message);
        }
    }
    note_place();
    // Where it runs now (follow_session_cwd), so that the row tells the truth.
    if (still->cwd != cwd_.string() || still->branch != branch) {
        if (auto placed = store::sessions::set_place(*db_, session_id_, cwd_.string(), branch);
            !placed) {
            log::warn("session place: {}", placed.error().message);
        }
    }
    titled_ = !still->title.empty();
    boost::system::error_code no_picks; // "[]": a session that never picked
    if (const auto picks = boost::json::parse(still->models_json, no_picks); !no_picks) {
        resumed_picks_ = picks_from_json(picks);
    }
    auto work = work_state_from(still->run_json);
    if (work.user_work) {
        share_user_work(std::move(*work.user_work));
    }
    unfinished_ = std::move(work.run);
    if (unfinished_ && still->status == "active") { // no lol wrote its end, and none has its lock
        unfinished_->so_far.killed = true;
    }
    resumed_ = unfinished_.has_value();
    // Once, here: the screen shows it from its first frame on. Some 1.5 us a reply.
    if (const auto used = store::usage::since(*db_, session_id_, 0)) {
        auto before = sum_of(*used);
        // A lol that was killed may have had a reply in flight, which was never billed to it.
        before.estimated = before.tokens > 0 && (still->status == "active" || work.estimated ||
                                                 (unfinished_ && unfinished_->so_far.estimated));
        ledger_->resume(before);
    } else {
        log::warn("what the session used before: {}", used.error().message);
    }
    // The provider the run itself used (its command's `model:`, else the session's) answered
    // before: down now, it is waited for.
    if (const auto ref =
            resumed_ ? split_ref(unfinished_->model.empty() ? still->model : unfinished_->model)
                     : std::nullopt) {
        hub_->wait_from_start(ref->provider);
        resumed_goal_ = unfinished_->goal;
    }
    main_tools_.toolbox->state("main").todo = std::move(work.todo);
    auto stored = store::messages::list(*db_, session_id_);
    if (!stored) {
        return std::unexpected(setup_error(stored.error().message, stored.error().fix));
    }
    // The store read every row that was not UTF-8 (written by an older lol) as valid text.
    if (const auto repaired = std::ranges::count_if(
            *stored, [](const store::StoredMessage& m) { return m.repaired; });
        repaired > 0) {
        warnings_.push_back(std::format("session {}: {} stored message{} not valid UTF-8; "
                                        "repaired (each bad byte is now U+FFFD)",
                                        session_id_,
                                        repaired,
                                        repaired == 1 ? " was" : "s were"));
    }
    auto back = read_back(*stored);
    if (back.lost > 0) {
        warnings_.push_back(
            std::format("session {}: {} stored message{} could not be read back ({}): "
                        "the conversation goes on without {}",
                        session_id_,
                        back.lost,
                        back.lost == 1 ? "" : "s",
                        back.why,
                        back.lost == 1 ? "it" : "them"));
    }
    if (back.changed) {
        compacted_ = true; // the next save writes the mended ones in their place
    }
    const bool as_sent =
        !back.changed && std::ranges::none_of(*stored, &store::StoredMessage::repaired);
    sent_ = as_sent ? std::move(work.sent) : work.sent.uncached();
    saved_sent_ = sent_;
    history_ = std::move(back.messages);
    saved_messages_ = history_.size();
    if (!history_.empty()) {
        saved_last_ = history_.back();
        saved_last_id_ = stored->back().id;
    }
    plan_ = std::move(work.plan);
    reviews_ = std::move(work.reviews);
    if (unfinished_) {
        unfinished_->under_way = work.under_way;
    }
    // Until the line that names them is saved.
    under_way_ = std::move(work.under_way);
    // No lol wrote its end; or the end of a turn that news began, which is no line's.
    if (!work.message.empty() || (!unfinished_ && !under_way_.empty())) {
        agent::add_user_text(history_, cut_off_note(CutOff::closed, under_way_));
    } else if (!unfinished_ && !history_.empty()) {
        if (work.last.report.empty() && history_.back().role == provider::Role::assistant) {
            work.last.report = provider::text_of(history_.back());
        }
        last_ = std::move(work.last);
    }
    return launch_.run.model.empty() ? resume_model(still->model) : std::expected<void, Error>{};
}

std::expected<void, Error> Session::resume_model(const std::string& model) {
    // Else its provider left the config, or lists it no more: the default goes on.
    if (!models_->provider_of(model).empty() && !resumed_model_gone_) {
        main_model_ = model;
    }
    return models_->check_price(main_model_);
}

// A resumed conversation begins with a summary that names main's file by the scratchpad, and that
// is a new one: the file is written again, from the archive. Here, not on the pool: main may look
// for it in its first step.
void Session::open_transcript() {
    if (scratchpad_) {
        transcript_.emplace(scratchpad());
    }
    if (history_.empty() || !provider::text_of(history_.front()).contains(Transcript::kMain)) {
        return;
    }
    if (const auto written = write_transcript(false); !written) {
        log::warn("the transcript of a resumed session: {}", written.error());
        main_tools_.toolbox->reminders("main")->push(
            "What your summary says of history.txt holds no more: the file could not be written "
            "again after this resume. Read the files, git and the plan instead.");
    }
}

std::expected<void, std::string> Session::write_transcript(bool with_current) {
    if (!transcript_) {
        return std::unexpected(std::string{"there is no scratchpad"});
    }
    std::vector<store::StoredMessage> rows;
    {
        const std::scoped_lock lock(db_mutex_);
        if (with_current && !saved_all_) { // a full disk: some of them are nowhere but in memory
            return std::unexpected(std::string{"the last save of the messages failed"});
        }
        auto archived = store::messages::archived(*db_, session_id_);
        if (!archived) {
            return std::unexpected(std::move(archived.error().message));
        }
        rows = std::move(*archived);
        if (with_current) { // a compaction replaces them, and only the next save archives them
            auto current = store::messages::list(*db_, session_id_);
            if (!current) {
                return std::unexpected(std::move(current.error().message));
            }
            std::ranges::move(*current, std::back_inserter(rows));
        }
    }
    return transcript_->write(std::move(rows), *scrubber_);
}

asio::awaitable<std::string> Session::keep_replaced(std::string agent,
                                                    provider::Messages replaced) {
    if (!transcript_) {
        co_return std::string{};
    }
    auto keep = [this, agent = std::move(agent), replaced = std::move(replaced)](
                    const std::stop_token&) -> std::string {
        // Main's from lol.db, which has a tool's output whole also where an elision has cut it out
        // of the conversation since. "": the summary between two runs, without a request to copy.
        auto where =
            agent.empty() || agent == "main"
                ? write_transcript(true).transform([] { return std::string{Transcript::kMain}; })
                : transcript_->add(agent, replaced, *scrubber_);
        if (!where) {
            log::warn("what a summary of {} replaced is not kept: {}", agent, where.error());
        }
        return std::move(where).value_or("");
    };
    co_return co_await tools::offload(blocking_.get_executor(), std::move(keep));
}

store::Result<void> Session::opens_another() {
    const std::scoped_lock lock(db_mutex_);
    return db_->opens_again();
}

bool Session::open_elsewhere(std::int64_t id) const {
    return store::SessionLock::held(paths_.locks(), id);
}

bool Session::once(std::string_view key) {
    const std::scoped_lock lock(db_mutex_);
    const auto first = store::kv::replace_if(*db_, std::format("once:{}", key), std::nullopt, "1");
    if (!first) {
        log::warn("once {}: {}", key, first.error().message);
    }
    return first.value_or(false);
}

bool Session::stopped_unexpectedly() {
    return !cut_off_.empty() && once(cut_off_);
}

std::expected<std::vector<store::UsageTotal>, std::string>
Session::usage_since(store::TimePoint since) {
    const std::scoped_lock lock(db_mutex_);
    return store::usage::totals(*db_, since).transform_error([](store::Error e) {
        return std::move(e.message);
    });
}

void Session::begin_bill(SoFar& run) {
    const std::scoped_lock lock(db_mutex_);
    save_due(); // the run before this one's
    const auto newest = store::usage::newest(*db_, session_id_);
    const auto session = store::sessions::get(*db_, session_id_);
    if (!newest || !session) {
        log::warn("the run's bill: {}", (newest ? session.error() : newest.error()).message);
        return; // nor can the run be saved
    }
    run.usage_after = *newest;
    run.subs_before = session->tokens_subs;
}

Earlier Session::earlier_of(const SoFar& run) {
    Earlier out{.worked = run.worked, .estimated = run.estimated || run.killed};
    if (run.older) {
        out.unknown.emplace_back("what it used, changed and checked under an older lol, which kept "
                                 "none of it: the numbers here count from after that");
    }
    if (run.killed) {
        out.unknown.emplace_back(
            "what it changed and checked in the last moments before lol was killed");
    }
    if (!run.usage_after) {
        return out; // it has not begun, or not in a lol that marks it
    }
    const std::scoped_lock lock(db_mutex_);
    auto bill = store::usage::since(*db_, session_id_, *run.usage_after);
    const auto session = store::sessions::get(*db_, session_id_);
    if (!bill || !session) {
        log::warn("the run's bill: {}", (bill ? session.error() : bill.error()).message);
        out.unknown.emplace_back("what it cost before: lol.db could not be read");
        return out;
    }
    out.by_model = std::move(*bill);
    out.tokens_subs = session->tokens_subs - run.subs_before;
    const auto used = sum_of(out.by_model);
    out.tokens = used.tokens;
    out.cost_usd = used.cost_usd;
    return out;
}

Earlier Session::earlier(std::string_view line) {
    const auto open = unfinished();
    const auto now = project();
    return open && adds_to_open_run(agent::parse_input(line, now->commands, skills_.get()))
               ? earlier_of(open->so_far)
               : Earlier{};
}

std::optional<Unfinished> Session::unfinished() const {
    const std::scoped_lock lock(agent_mutex_);
    return unfinished_;
}

// status.yml of the run's plan, its mechanical fields brought up to what the tools reported (12 §
// 5). Called on main's strand, which owns its todo list: the facts are taken here, the file is
// read and written on the blocking pool. Nothing without a plan of the run's own.
void Session::keep_plan_status() {
    auto dir = facts_->plan().dir;
    if (dir.empty()) {
        return;
    }
    PlanStatusFacts facts{
        .todo = todo(),
        .prs = facts_->ledger().entries(),
        .evidence = evidence_of(commands_.proofs(), *scrubber_), // no key, no token
        .today = std::format(
            "{:%F}", std::chrono::floor<std::chrono::days>(std::chrono::system_clock::now()))};
    asio::post(plan_status_,
               [repo = repo_root_,
                cwd = cwd_,
                dir = std::move(dir), // of the first file written: maybe one below the plan's own
                facts = std::move(facts),
                locks = &locks_] { // outlives the pool: the destructor joins it first
                   const auto plan = plan_dir_of(repo, cwd, dir, {});
                   if (!plan) {
                       return; // the plan keeps none
                   }
                   const auto path = *plan / "status.yml";
                   if (const auto written = update_plan_status(path, facts, locks); !written) {
                       log::warn("plan status {}: {}", path.string(), written.error());
                   }
               });
}

void Session::note_plan(std::string_view goal) {
    const auto plan = facts_->plan();
    const auto& root = repo_root_.empty() ? cwd_ : repo_root_;
    std::string dir;
    if (!plan.dir.empty() && !plan.built) {
        // That of a file it wrote may lie below the plan's own.
        const auto own = plan_dir_of(repo_root_, cwd_, plan.dir, {});
        dir = (own ? own->lexically_relative(root.lexically_normal()) : fs::path{plan.dir})
                  .generic_string();
    }
    const std::scoped_lock lock(agent_mutex_);
    if (plan.built && !plan_.empty() && goal.contains(plan_)) {
        plan_.clear();
    }
    if (!plan.dir.empty()) {
        plan_ = std::move(dir);
    }
}

std::string Session::plan_to_build() const {
    const std::scoped_lock lock(agent_mutex_);
    std::error_code gone;
    const auto& root = repo_root_.empty() ? cwd_ : repo_root_;
    return !plan_.empty() && fs::is_directory(root / plan_, gone) ? plan_ + "/" : std::string{};
}

std::optional<LastReport> Session::last_report() const {
    const std::scoped_lock lock(agent_mutex_);
    return last_;
}

void Session::keep_report(std::string report,
                          std::optional<ui::Report> measured,
                          std::size_t width) {
    if (unfinished()) {
        return; // what it is waiting for is said then
    }
    LastReport last{.report = scrubber_->scrub(std::move(report))};
    if (measured) {
        measured->running.reset(); // true of this lol alone
        last.rows = ui::render_report(
            app::scrubbed(std::move(*measured),
                          [this](std::string_view text) { return scrubber_->scrub(text); }),
            width,
            ui::Style{});
    }
    {
        const std::scoped_lock lock(agent_mutex_);
        last_ = std::move(last);
    }
    if (end_saved_) { // else it goes with the end, into the next save
        save_work();
    }
}

void Session::set_unfinished(std::optional<Unfinished> run) {
    // The same goal, or it with what the user added below ("go on"): still the resumed run.
    const auto goes_on = [&run](std::string_view goal) {
        return run && run->goal.starts_with(goal) &&
               (run->goal.size() == goal.size() || run->goal[goal.size()] == '\n');
    };
    const std::scoped_lock lock(agent_mutex_);
    if (resumed_goal_ && !goes_on(*resumed_goal_)) {
        hub_->stop_waiting_from_start(); // a new goal may name a host that never answered
        resumed_goal_.reset();
    }
    unfinished_ = std::move(run);
}

void Session::set_message(std::string line) {
    const std::scoped_lock lock(agent_mutex_);
    message_ = std::move(line);
}

WorkState Session::work_state() {
    WorkState state{.run = unfinished(), .todo = main_tools_.toolbox->state("main").todo};
    state.estimated = ledger_->session().estimated;
    // `lol -c -p` watches none, and keeps them for who does.
    state.reviews = launch_.run.headless ? reviews_ : gh_->state().reviews_kept();
    {
        const std::scoped_lock lock(agent_mutex_);
        state.message = message_;
        if (!state.run && user_work_) {
            state.user_work = *user_work_;
        }
        if (!state.run && state.message.empty()) {
            state.last = last_.value_or(LastReport{});
        }
        state.plan = plan_;
        state.under_way = under_way_;
    }
    const auto scrub = [this](std::string& text) { text = scrubber_->scrub(text); };
    scrub(state.message);
    if (state.run) {
        scrub(state.run->goal);
        for (auto& d : state.run->decided) {
            scrub(d.question);
            scrub(d.answer);
        }
        std::ranges::for_each(state.run->done_when, scrub);
        std::ranges::for_each(state.run->gaps, scrub);
        scrub(state.run->report);
        std::ranges::for_each(state.run->so_far.files, scrub, &FileChange::path);
        std::ranges::for_each(state.run->so_far.checks, scrub, &PastCheck::command);
    }
    for (auto& item : state.todo) {
        scrub(item.text);
        scrub(item.pr);
        scrub(item.why);
        std::ranges::for_each(item.needs, scrub);
    }
    return state;
}

std::optional<std::string> Session::saving_news(const store::Result<void>& saved, bool at_end) {
    if (saved.has_value() == !save_fails_) {
        return std::nullopt;
    }
    save_fails_ = !saved;
    if (saved) {
        return "this session is saved again, with all that was missing";
    }
    if (at_end) {
        return std::nullopt; // save_end() says it
    }
    const auto& [code, why, fix] = saved.error();
    return std::format("this session cannot be saved: {}. The work goes on, but a resume would "
                       "begin at the last saved step{}",
                       why,
                       code == store::Code::full ? std::format(" (fix: {})", fix) : "");
}

void Session::note_under_way(const provider::ToolCall& call) {
    auto line = call_line(call, *scrubber_);
    if (line.empty()) {
        return;
    }
    {
        const std::scoped_lock lock(agent_mutex_);
        under_way_.push_back(std::move(line));
    }
    const bool fails = [this] {
        const std::scoped_lock lock(db_mutex_);
        return save_fails_;
    }();
    if (!fails) { // else each call would wait for a locked lol.db, and the user knows
        save_work();
    }
}

void Session::none_under_way() {
    const std::scoped_lock lock(agent_mutex_);
    under_way_.clear();
}

void Session::save_work(std::string_view status) {
    auto work = work_state();
    std::unique_lock lock(db_mutex_);
    work.sent = saved_sent_; // the stored messages' own, whatever was sent since
    const auto save = [&]() -> store::Result<void> {
        auto txn = store::Txn::begin(*db_);
        if (!txn) {
            return std::unexpected(txn.error());
        }
        auto ok = store::sessions::set_run(*db_, session_id_, to_json(work));
        if (ok && !status.empty()) {
            ok = store::sessions::set_status(*db_, session_id_, scrubber_->scrub(status));
        }
        return ok ? txn->commit() : ok;
    };
    const auto ok = save();
    if (ok) {
        store_typed();
    } else {
        log::warn("saving the run: {}", ok.error().message);
    }
    // A small write can fit where the messages do not: theirs alone says that it works again.
    const auto news = ok ? std::nullopt : saving_news(ok);
    lock.unlock(); // the screen has a lock of its own
    if (news) {
        fanout_.on_notice(*news);
    }
}

void Session::typed(std::span<const ui::Pastes::Piece> line) {
    std::size_t size = 0;
    for (const auto& piece : line) {
        size += piece.text.size();
    }
    if (size < 2 || size > kTypedKept) { // the prompt's history has none of one letter either
        return;
    }
    auto json = typed_to_json(line, *scrubber_);
    const std::scoped_lock lock(typed_mutex_);
    typed_.push_back(std::move(json));
}

void Session::store_typed() {
    const auto lines = [this] {
        const std::scoped_lock lock(typed_mutex_);
        return std::exchange(typed_, {});
    }();
    if (lines.empty()) {
        return;
    }
    const auto save = [&]() -> store::Result<std::vector<std::int64_t>> {
        auto txn = store::Txn::begin(*db_);
        if (!txn) {
            return std::unexpected(txn.error());
        }
        std::vector<std::int64_t> ids;
        for (const auto& line : lines) {
            const auto id = store::typed::add(*db_, session_id_, typed_repo_, line);
            if (!id) {
                return std::unexpected(id.error());
            }
            ids.push_back(*id);
        }
        if (auto ok = txn->commit(); !ok) {
            return std::unexpected(ok.error());
        }
        return ids;
    };
    const auto ids = save();
    if (!ids) { // these are lost to a later ↑: lol.db may have had no room for their table
        log::warn("typed lines: {}", ids.error().message);
        return;
    }
    launch_.own_typed.insert(launch_.own_typed.end(), ids->begin(), ids->end());
}

std::vector<std::vector<ui::Pastes::Piece>> Session::typed_before() {
    const std::scoped_lock lock(db_mutex_);
    const auto stored = store::typed::lines(*db_, typed_repo_, launch_.own_typed);
    if (!stored) {
        log::warn("typed lines: {}", stored.error().message);
        return {};
    }
    std::vector<std::vector<ui::Pastes::Piece>> out;
    out.reserve(stored->size());
    for (const auto& json : *stored) {
        if (auto line = typed_from_json(json)) {
            out.push_back(std::move(*line));
        }
    }
    return out;
}

std::vector<std::int64_t> Session::own_typed() {
    const std::scoped_lock lock(db_mutex_);
    return launch_.own_typed;
}

void Session::title_session(std::string_view line) {
    if (titled_) {
        return;
    }
    titled_ = true;
    // Scrubbed before the cut: half a key is no longer one the scrubber knows.
    const auto scrubbed_line = scrubber_->scrub(std::string{line});
    const std::scoped_lock lock(db_mutex_);
    title_ = agent::first_line(scrubbed_line, 80);
    save_due();
}

void Session::record_usage(store::UsageRow row) {
    const auto now = std::chrono::system_clock::now();
    const auto same = [&row](const Used& before) {
        const auto& b = before.row;
        return b.profile == row.profile && b.provider == row.provider && b.model == row.model &&
               b.subagent == row.subagent && b.cost_usd.has_value() == row.cost_usd.has_value();
    };
    const auto it = used_.size() < kUsedKept ? used_.end() : std::ranges::find_if(used_, same);
    if (it == used_.end()) {
        used_.push_back({.row = std::move(row), .at = now});
    } else {
        auto& sum = it->row;
        sum.tokens.in += row.tokens.in;
        sum.tokens.out += row.tokens.out;
        sum.tokens.cached += row.tokens.cached;
        if (sum.cost_usd) {
            *sum.cost_usd += row.cost_usd.value_or(0);
        }
    }
    if (!save_fails_) { // else each reply would wait for a locked lol.db, and the next save has it
        save_due();
    }
}

void Session::save_due() {
    if (used_.empty() && title_.empty()) {
        return;
    }
    const auto write = [this]() -> store::Result<void> {
        auto txn = store::Txn::begin(*db_);
        if (!txn) {
            return std::unexpected(txn.error());
        }
        if (!title_.empty()) {
            if (auto ok = store::sessions::set_title(*db_, session_id_, title_); !ok) {
                return ok;
            }
        }
        for (const auto& [row, at] : used_) {
            if (auto ok = store::usage::record(*db_, row, at); !ok) {
                return ok;
            }
        }
        return txn->commit();
    };
    if (auto ok = write(); !ok) {
        if (used_.empty()) {
            log::warn("session title: {}", ok.error().message);
        } else {
            log::warn("usage record: {}", ok.error().message);
        }
        return; // the next save has them
    }
    used_.clear();
    title_.clear();
}

void Session::note_place() {
    const auto here = store::scope_of(cwd_.string(), repo_root_.string());
    if (auto noted = store::places::note(*db_, session_id_, here); !noted) {
        log::warn("session place: {}", noted.error().message);
    }
}

void Session::adopt_moved() {
    std::vector<std::string> scopes{store::scope_of(cwd_.string(), repo_root_.string())};
    if (typed_repo_ != scopes.front()) { // a worktree: its checkout has the typed lines
        scopes.push_back(typed_repo_);
    }
    for (const auto& scope : scopes) {
        std::vector<std::string> told;
        {
            const std::scoped_lock lock(db_mutex_);
            const auto names = store::places::adopt(*db_, scope, paths_.locks());
            if (!names) {
                log::warn("session place: {}", names.error().message);
                continue;
            }
            for (const auto& was : *names) {
                told.push_back(std::format("{} was {}: its sessions are here now", scope, was));
                if (const auto left = store::sessions::latest(*db_, was); left && !left->empty()) {
                    told.back() +=
                        ". These stayed there (open, or of a lol before v1.21):" +
                        by_number(std::span{*left}.first(std::min(left->size(), kGoneShown)));
                }
            }
        }
        std::ranges::for_each(told, [this](const auto& line) { say_opening(line); });
    }
}

std::string Session::of_gone_dirs() {
    const auto here = store::scope_of(cwd_.string(), repo_root_.string());
    const std::scoped_lock lock(db_mutex_);
    const auto found = store::places::sessions_of_gone(*db_, here, kGoneShown);
    if (!found || found->empty()) {
        return {};
    }
    return ". Was this directory renamed? These ran in one that is gone:" + by_number(*found);
}

bool Session::save_history() {
    if (end_saved_) {
        return save_messages(history_, work_state());
    }
    // The last run's end did not fit then: with its messages alone, a resume would do it again.
    end_saved_ = save_messages(history_, work_state(), end_status_);
    return end_saved_;
}

void Session::save_end(std::string status) {
    end_status_ = std::move(status);
    end_saved_ = save_messages(history_, work_state(), end_status_);
    if (!end_saved_) {
        const auto why = [this] {
            const std::scoped_lock lock(db_mutex_);
            return save_error_;
        }();
        fanout_.on_notice(std::format("the end of this run could not be saved ({}): a resume goes "
                                      "on from the last step that was",
                                      why));
    }
}

bool Session::keep_end() {
    return end_saved_ || save_history();
}

bool Session::save_messages(const provider::Messages& history,
                            std::optional<WorkState> work,
                            std::string_view status) {
    std::unique_lock lock(db_mutex_);
    const auto now = std::chrono::system_clock::now();
    auto last_id = saved_last_id_;
    auto as_sent = compacted_ || saved_as_sent_;
    const auto save = [&]() -> store::Result<void> {
        auto txn = store::Txn::begin(*db_);
        if (!txn) {
            return std::unexpected(txn.error());
        }
        // A line typed after an Esc joins the unanswered user message, which is already stored.
        const bool extended = saved_messages_ > 0 && saved_messages_ <= history.size() &&
                              !(history[saved_messages_ - 1] == saved_last_);
        const bool rewrite = compacted_;
        if (extended && !rewrite) {
            const auto m = stored_form(history[saved_messages_ - 1], *scrubber_);
            as_sent = as_sent && m == history[saved_messages_ - 1];
            if (auto ok = store::messages::update(*db_,
                                                  last_id,
                                                  boost::json::serialize(provider::to_json(m)),
                                                  true,
                                                  tokens_of(m.usage),
                                                  now);
                !ok) {
                return ok;
            }
        }
        if (rewrite) {
            if (auto ok = store::messages::clear(*db_, session_id_); !ok) {
                return ok;
            }
        }
        for (std::size_t i = rewrite ? 0 : saved_messages_; i < history.size(); ++i) {
            const auto m = stored_form(history[i], *scrubber_);
            as_sent = as_sent && m == history[i];
            auto ok = store::messages::append(
                *db_,
                session_id_,
                store::NewMessage{.role = std::string{provider::to_string(m.role)},
                                  .content_json = boost::json::serialize(provider::to_json(m)),
                                  .model = m.model,
                                  .tokens = tokens_of(m.usage),
                                  .complete = true},
                now);
            if (!ok) {
                return std::unexpected(ok.error());
            }
            last_id = *ok;
        }
        if (work) {
            work->sent = as_sent ? sent_ : sent_.uncached();
            work->sent.tail = scrubber_->scrub(work->sent.tail);
            work->sent.told = scrubber_->scrub(work->sent.told);
            work->sent.prompt = scrubber_->scrub(work->sent.prompt);
            work->sent.known = scrubber_->scrub(work->sent.known);
            if (auto ok = store::sessions::set_run(*db_, session_id_, to_json(*work)); !ok) {
                return ok;
            }
        }
        if (!status.empty()) {
            if (auto ok = store::sessions::set_status(*db_, session_id_, scrubber_->scrub(status));
                !ok) {
                return ok;
            }
        }
        return txn->commit();
    };
    const auto ok = save();
    saved_all_ = ok.has_value();
    const auto news = saving_news(ok, !status.empty() && status != "active");
    const auto tell = [&] {
        lock.unlock(); // the screen has a lock of its own
        if (news) {
            fanout_.on_notice(*news);
        }
    };
    if (!ok) {
        log::warn("saving messages: {}", ok.error().message);
        save_error_ = ok.error().message;
        tell();
        return false; // the next save retries from the same place
    }
    saved_last_id_ = last_id;
    saved_as_sent_ = as_sent;
    if (work) {
        saved_sent_ = std::move(work->sent);
    }
    saved_messages_ = history.size();
    saved_last_ = history.empty() ? provider::Message{} : history.back();
    compacted_ = false;
    // Each in a transaction of its own: some errors undo the whole one they happen in, and neither
    // may cost the conversation.
    save_due();
    store_typed();
    tell();
    return true;
}

} // namespace lol::app
