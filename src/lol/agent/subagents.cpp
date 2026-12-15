// GCC's -Wnull-dereference runs after inlining and, under -O2 -fsanitize=thread, flags the
// strand comparison Asio reaches through any_executor::equal_ex (a pointer Asio has already
// checked); the same false positive src/lol/net silences. Suppression covers only the headers
// first included here: this file's own code keeps the warning.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnull-dereference"
#endif
#include "lol/agent/subagents.hpp"

#include "lol/agent/files.hpp"
#include "lol/agent/history.hpp"
#include "lol/prompt/render.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <fstream>
#include <set>
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace lol::agent {

namespace asio = boost::asio;
namespace fs = std::filesystem;

namespace {

constexpr std::array kBuiltinRoles = {
    std::string_view{"worker"},
    std::string_view{"explore"},
    std::string_view{"review"},
};

bool read_only_role(std::string_view role) {
    return role == "explore" || role == "review";
}

boost::json::object task_schema() {
    auto str = boost::json::object{{"type", "string"}};
    return boost::json::object{
        {"type", "object"},
        {"properties",
         boost::json::object{
             {"role",
              boost::json::object{{"type", "string"},
                                  {"description", "worker | explore | review | a repo role"}}},
             {"prompt", str},
             {"why",
              boost::json::object{{"type", "string"}, {"description", "what the answer feeds"}}},
             {"files_owned",
              boost::json::object{{"type", "array"},
                                  {"items", str},
                                  {"description", "globs this agent alone may edit"}}},
             {"model", str},
             {"background", boost::json::object{{"type", "boolean"}}},
             {"id",
              boost::json::object{{"type", "string"},
                                  {"description", "follow-up to a live agent, by name"}}},
         }},
        {"required", boost::json::array{"prompt"}},
    };
}

std::string arg_string(const boost::json::object& args, std::string_view key) {
    if (const auto* v = args.if_contains(key); v != nullptr && v->is_string()) {
        return std::string(v->get_string());
    }
    return {};
}

std::string join(const std::vector<std::string>& items, std::string_view sep) {
    std::string out;
    for (const auto& i : items) {
        if (!out.empty()) {
            out += sep;
        }
        out += i;
    }
    return out;
}

CallOutcome error(const provider::ToolCall& call, std::string text) {
    return CallOutcome{provider::ToolResult{call.id, std::move(text), true}};
}

std::string format_duration(std::chrono::steady_clock::duration d) {
    auto s = std::chrono::duration_cast<std::chrono::seconds>(d).count();
    if (s < 60) {
        return std::format("{}s", s);
    }
    return std::format("{}m{:02}s", s / 60, s % 60);
}

} // namespace

namespace {

// What a path holds, for the post-run audit: a regular file's content, a symlink's target text
// (never followed: it may point at a pipe), another kind by its type; 0 = gone.
std::uint64_t entry_hash(const fs::path& path) {
    std::error_code ec;
    const auto st = fs::symlink_status(path, ec);
    if (ec || !fs::exists(st)) {
        return 0;
    }
    if (fs::is_symlink(st)) {
        auto target = fs::read_symlink(path, ec);
        return fnv1a("link:" + (ec ? std::string{} : target.string()));
    }
    if (fs::is_regular_file(st)) {
        // In chunks: an untracked multi-gigabyte artifact is hashed, never held whole.
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            return fnv1a("unreadable");
        }
        std::array<char, std::size_t{64} * 1024> buf{};
        auto h = fnv1a("file:");
        while (in.read(buf.data(), static_cast<std::streamsize>(buf.size())) || in.gcount() > 0) {
            h = fnv1a(std::string_view(buf.data(), static_cast<std::size_t>(in.gcount())), h);
        }
        return in.bad() ? fnv1a("unreadable") : h;
    }
    return fnv1a(std::format("type:{}", static_cast<int>(st.type())));
}

} // namespace

struct Hive::Member {
    std::string name;
    std::string role;
    std::vector<std::string> files;
    std::vector<std::string> models;
    std::unique_ptr<ToolSet> tools;
    std::unique_ptr<Agent> agent;
    std::shared_ptr<Mailbox> inbox;
    bool busy = false;
    bool cancel_requested = false; // Esc before the agent existed: honoured once it does
};

std::shared_ptr<Hive> Hive::create(asio::any_io_executor executor, HiveDeps deps, HiveSetup setup) {
    return std::shared_ptr<Hive>(new Hive(std::move(executor), std::move(deps), std::move(setup)));
}

Hive::Hive(asio::any_io_executor executor, HiveDeps deps, HiveSetup setup)
    : executor_(executor)
    , deps_(std::move(deps))
    , setup_(std::move(setup))
    , gate_(executor, std::max<std::size_t>(1, setup_.width))
    , done_(executor, 64) {
}

std::size_t Hive::running() const {
    std::scoped_lock lock(mu_);
    return running_;
}

void Hive::cancel_all() {
    std::scoped_lock lock(mu_);
    for (const auto& [name, m] : members_) {
        if (!m->busy) { // busy includes queued for a slot and mid-spawn
            continue;
        }
        if (m->agent) {
            m->agent->cancel();
        } else {
            m->cancel_requested = true;
        }
    }
}

asio::awaitable<void> Hive::shutdown() {
    {
        std::scoped_lock lock(mu_);
        closing_ = true; // a background task admitted from here on starts cancelled
    }
    cancel_all();
    std::size_t pending = 0;
    {
        std::scoped_lock lock(mu_);
        pending = background_started_;
        background_started_ = 0;
    }
    for (std::size_t i = 0; i < pending; ++i) {
        co_await done_.async_receive(asio::as_tuple(asio::use_awaitable));
    }
}

LocalTool Hive::send_tool(std::string sender) {
    LocalTool t;
    t.def.name = "send";
    t.def.description =
        "Message another participant: to \"main\", an agent's name, or \"all\". Delivered at the "
        "receiver's next tool boundary; never interrupts. Use it for collisions, contract changes, "
        "and where the real bug is.";
    t.def.schema = boost::json::object{
        {"type", "object"},
        {"properties",
         boost::json::object{{"to", boost::json::object{{"type", "string"}}},
                             {"text", boost::json::object{{"type", "string"}}}}},
        {"required", boost::json::array{"to", "text"}},
    };
    t.parallel_safe = true;
    // Weak: members' tool sets hold this tool and the hive holds the members.
    t.run = [weak = weak_from_this(), sender = std::move(sender)](const provider::ToolCall& call,
                                                                  const CallContext& /*ctx*/) {
        auto self = weak.lock();
        if (!self) {
            return ready(error(call, "send: the session's agents have shut down"));
        }
        auto to = arg_string(call.args, "to");
        auto text = arg_string(call.args, "text");
        if (to.empty()) {
            return ready(error(
                call, "send needs {\"to\": \"main\" | \"<agent>\" | \"all\", \"text\": \"…\"}"));
        }
        auto sent = self->deps_.post.send(sender, to, text);
        return ready(sent ? CallOutcome{provider::ToolResult{call.id, *sent}}
                          : error(call, sent.error()));
    };
    return t;
}

LocalTool Hive::task_tool() {
    LocalTool t;
    t.def.name = "task";
    t.def.description =
        "Spawn a subagent (role worker, explore, review, or a repo role) with its own context; "
        "returns its final report. files_owned is its exclusive edit set. background: true returns "
        "at once and the report arrives as mail. id: a follow-up to an agent that already holds "
        "those paths. Many task calls in one step run in parallel, up to the width cap.";
    t.def.schema = task_schema();
    t.parallel_safe = true; // agents own disjoint files, so siblings may run side by side
    t.run = [weak = weak_from_this()](const provider::ToolCall& call, const CallContext& ctx) {
        auto self = weak.lock();
        if (!self) {
            return ready(error(call, "task: the session's agents have shut down"));
        }
        return task_holding(std::move(self), call, ctx);
    };
    return t;
}

asio::awaitable<CallOutcome> Hive::task_holding(std::shared_ptr<Hive> self,
                                                const provider::ToolCall& call,
                                                const CallContext& ctx) {
    co_return co_await self->task(call, ctx);
}

asio::awaitable<void> Hive::run_background(std::shared_ptr<Hive> self,
                                           std::shared_ptr<Member> member,
                                           std::string brief,
                                           std::string parent) {
    auto report = co_await self->run_member(member, std::move(brief));
    auto sent = self->deps_.post.send(member->name, parent, "finished:\n" + report.text);
    if (!sent) {
        // The parent left (its run ended): the report still reaches the session log.
        self->deps_.observer.on_mail(member->name, parent, "undelivered: " + report.text);
    }
    co_await self->done_.async_send(boost::system::error_code{},
                                    asio::as_tuple(asio::use_awaitable));
}

std::string Hive::unique_name_locked(std::string_view role, const std::vector<std::string>& files) {
    std::string label;
    if (!files.empty()) {
        std::string_view f = files.front();
        auto wild = f.find_first_of("*?[{");
        f = f.substr(0, wild);
        while (f.ends_with('/')) {
            f.remove_suffix(1);
        }
        label = f;
    }
    auto base = label.empty() ? std::string(role) : std::format("{}:{}", role, label);
    if (!members_.contains(base) && !label.empty()) {
        return base;
    }
    for (int n = 1;; ++n) {
        auto name = std::format("{}:{}", base, n);
        if (!members_.contains(name)) {
            return name;
        }
    }
}

namespace {

// A one-line command output without its trailing newline.
std::string_view trim_line(std::string_view s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
        s.remove_suffix(1);
    }
    return s;
}

// Splits NUL-terminated fields (git -z output).
std::vector<std::string_view> nul_fields(std::string_view text) {
    std::vector<std::string_view> out;
    while (!text.empty()) {
        auto field = text.substr(0, text.find('\0'));
        text.remove_prefix(std::min(text.size(), field.size() + 1));
        out.push_back(field);
    }
    return out;
}

} // namespace

asio::awaitable<Hive::TreeState> Hive::tree_state() {
    TreeState out;
    // Porcelain paths are relative to the checkout's root, wherever the hive runs from.
    auto top = co_await deps_.shell.run("git rev-parse --show-toplevel", deps_.cwd);
    out.top =
        top && top->exit_code == 0 ? fs::path(std::string(trim_line(top->output))) : deps_.cwd;
    auto head = co_await deps_.shell.run("git rev-parse --verify -q HEAD", out.top);
    out.head = head && head->exit_code == 0 ? std::string(trim_line(head->output)) : std::string{};
    // -z: raw pathnames (no quoting of tabs or non-ASCII); a rename or copy, flagged in either
    // column, is `XY to\0from\0`, and both sides count.
    auto r = co_await deps_.shell.run("git status --porcelain -z --untracked-files=all", out.top);
    if (!r || r->exit_code != 0) {
        co_return out;
    }
    const auto fields = nul_fields(r->output);
    for (std::size_t i = 0; i < fields.size(); ++i) {
        const auto record = fields[i];
        if (record.size() < 4) {
            continue;
        }
        std::vector<std::string_view> paths{record.substr(3)};
        const bool moved =
            record[0] == 'R' || record[0] == 'C' || record[1] == 'R' || record[1] == 'C';
        if (moved && i + 1 < fields.size()) {
            paths.push_back(fields[++i]);
        }
        for (auto path : paths) {
            out.files.emplace(path, entry_hash(out.top / path));
        }
    }
    co_return out;
}

asio::awaitable<std::vector<std::string>> Hive::committed_between(const TreeState& before,
                                                                  const TreeState& after) {
    std::vector<std::string> out;
    if (after.head.empty() || before.head == after.head) {
        co_return out;
    }
    auto from = before.head;
    if (from.empty()) {
        // The worker made the repo's first commit: everything in it is new. The empty tree's id
        // depends on the object format, so git names it.
        auto empty = co_await deps_.shell.run("git hash-object -t tree /dev/null", after.top);
        if (!empty || empty->exit_code != 0) {
            co_return out;
        }
        from = std::string(trim_line(empty->output));
    }
    // --no-renames: a rename out of an unowned path shows both its sides.
    auto r = co_await deps_.shell.run(
        std::format("git diff --no-renames --name-only -z {} {}", from, after.head), after.top);
    if (r && r->exit_code == 0) {
        for (auto f : nul_fields(r->output)) {
            if (!f.empty()) {
                out.emplace_back(f);
            }
        }
    }
    co_return out;
}

// GCC 14 (PR 109224) inlines Asio's awaitable frame operator new down to aligned_alloc in this
// coroutine's ramp under -O2 and then reports the frame's own operator delete as a mismatch. It
// is the pair Asio declares; the false positive is scoped to spawn and run_member, as in
// src/lol/provider/fuel.cpp.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
asio::awaitable<std::expected<std::shared_ptr<Hive::Member>, std::string>>
Hive::spawn(const boost::json::object& args) {
    auto role = arg_string(args, "role");
    if (role.empty()) {
        role = "worker";
    }
    const auto* role_def = deps_.roles.find(role);
    if (role_def == nullptr && std::ranges::find(kBuiltinRoles, role) == kBuiltinRoles.end()) {
        std::string known = "worker, explore, review";
        for (const auto& r : deps_.roles.roles) {
            known += ", " + r.name;
        }
        co_return std::unexpected(std::format("unknown role {}; roles: {}", role, known));
    }
    std::vector<std::string> files;
    if (const auto* f = args.if_contains("files_owned"); f != nullptr) {
        if (!f->is_array()) {
            co_return std::unexpected("files_owned must be a list of globs");
        }
        for (const auto& g : f->get_array()) {
            if (!g.is_string()) {
                co_return std::unexpected("files_owned must be a list of globs");
            }
            files.emplace_back(g.get_string());
        }
    }
    const bool read_only = read_only_role(role);
    if (read_only && !files.empty()) {
        co_return std::unexpected(
            std::format("role {} is read-only: give it no files_owned", role));
    }

    auto member = std::make_shared<Member>();
    member->role = role;
    member->files = files;

    // Models: an explicit `model`, then the role file's, then the staff's list for the role.
    member->models = deps_.staff.models_for(read_only ? std::string_view(role) : "worker");
    auto pick = arg_string(args, "model");
    if (pick.empty() && role_def != nullptr) {
        pick = role_def->model;
    }
    if (!pick.empty()) {
        auto id = deps_.resolver.resolve(pick);
        if (id) {
            std::erase(member->models, *id);
            member->models.insert(member->models.begin(), *id);
        } else if (!arg_string(args, "model").empty()) {
            co_return std::unexpected(std::format("model {}: {}", pick, id.error()));
        }
        // An unknown vendor id in a repo role file falls back to the staff (docs/idea/08).
    }

    // Name and entry in one step, so two concurrent spawns never pick the same name; busy until
    // its first run ends, so no follow-up slips in meanwhile.
    {
        std::scoped_lock lock(mu_);
        member->name = unique_name_locked(role, files);
        member->busy = true;
        members_[member->name] = member;
    }
    std::vector<LocalTool> local{send_tool(member->name)};
    member->tools = std::make_unique<ToolSet>(deps_.tools, std::move(local));
    member->tools->deny({"task", "set_models", "done_when"});
    if (read_only) {
        member->tools->deny({"edit", "write", "undo"});
    }
    if (role_def != nullptr && !role_def->tools.empty()) {
        std::set<std::string, std::less<>> allowed(role_def->tools.begin(), role_def->tools.end());
        allowed.insert("send");
        member->tools->allow_only(std::move(allowed));
    }

    if (!files.empty()) {
        if (auto claimed = deps_.ownership.claim(member->name, files); !claimed) {
            std::scoped_lock lock(mu_);
            members_.erase(member->name);
            co_return std::unexpected(claimed.error());
        }
    }
    member->inbox = deps_.post.join(member->name);
    AgentSpec spec;
    spec.name = member->name;
    spec.role = role;
    spec.models = member->models;
    spec.system = setup_.system;
    spec.max_tokens = setup_.max_tokens;
    spec.window = setup_.window;
    spec.compact = setup_.compact;
    spec.instructions = setup_.instructions;
    Services services{deps_.model,
                      *member->tools,
                      deps_.observer,
                      deps_.cwd,
                      deps_.scratch_dir,
                      member->inbox,
                      deps_.commands,
                      deps_.compactor,
                      &deps_.ownership,
                      nullptr};
    auto agent = std::make_unique<Agent>(executor_, std::move(spec), std::move(services));
    {
        std::scoped_lock lock(mu_);
        member->agent = std::move(agent);
        if (member->cancel_requested) {
            member->agent->cancel(); // Esc arrived while it was being built: it never starts
        }
    }
    co_return member;
}

asio::awaitable<Hive::Report> Hive::run_member(std::shared_ptr<Member> member, std::string brief) {
    auto [queued] =
        co_await gate_.async_send(boost::system::error_code{}, asio::as_tuple(asio::use_awaitable));
    if (queued) {
        // Esc while it waited for a slot: it holds none, so it must not give one back.
        if (!member->files.empty()) {
            deps_.ownership.release(member->name);
        }
        std::scoped_lock lock(mu_);
        member->busy = false;
        co_return Report{std::format("agent {} cancelled before it started", member->name), false};
    }

    struct Slot {
        Gate& gate;

        explicit Slot(Gate& g) : gate(g) {}

        Slot(const Slot&) = delete;
        Slot& operator=(const Slot&) = delete;
        Slot(Slot&&) = delete;
        Slot& operator=(Slot&&) = delete;

        ~Slot() {
            gate.try_receive([](boost::system::error_code) {});
        }
    } slot{gate_};

    {
        std::scoped_lock lock(mu_);
        member->busy = true;
        ++running_;
    }
    if (!member->files.empty()) {
        // Re-claim on a follow-up; a fresh spawn already holds it.
        if (auto claimed = deps_.ownership.claim(member->name, member->files); !claimed) {
            std::scoped_lock lock(mu_);
            member->busy = false;
            --running_;
            co_return Report{
                std::format("agent {} could not start: {}", member->name, claimed.error()), false};
        }
    }
    deps_.post.attach(member->name, member->inbox);
    deps_.observer.on_agent(
        member->name, member->role, AgentPhase::start, member->agent->model(), member->files);
    // `bash` can write anywhere (read-only roles too): snapshot the tree to audit after.
    const auto before = co_await tree_state();
    const auto t0 = std::chrono::steady_clock::now();
    const auto usage_before = member->agent->usage();

    std::optional<TurnEnd> finished;
    std::string internal_error;
    try {
        finished = co_await asio::co_spawn(
            member->agent->strand(), member->agent->run(std::move(brief)), asio::use_awaitable);
    } catch (const std::exception& e) {
        internal_error = e.what();
    }
    std::string body;
    if (!finished) {
        body = std::format("failed: internal error: {}", internal_error);
    } else if (finished->status == TurnEnd::Status::cancelled) {
        body = "cancelled before it finished";
    } else if (finished->status == TurnEnd::Status::failed) {
        body = "failed: " + finished->text;
    } else {
        body = finished->text.empty() ? "(the agent ended without a report)" : finished->text;
    }

    // Diff the tree against the set and report, not block (05 § Limits). A path dirty before
    // counts when its content changed; one that became clean counts too.
    // Commits it made count too: a clean tree after a commit hides nothing.
    const auto after = co_await tree_state();
    auto owned = [&](std::string_view p) {
        // The live claim decides, as it did for each write: aliases resolve the same way.
        return !member->files.empty() &&
               deps_.ownership.check_write(member->name, after.top / std::string(p)).has_value();
    };
    std::set<std::string, std::less<>> outside;
    for (const auto& [p, hash] : after.files) {
        auto was = before.files.find(p);
        if (!owned(p) && (was == before.files.end() || was->second != hash)) {
            outside.insert(p);
        }
    }
    for (const auto& [p, hash] : before.files) {
        if (!owned(p) && !after.files.contains(p)) {
            outside.insert(p);
        }
    }
    for (const auto& p : co_await committed_between(before, after)) {
        if (!owned(p)) {
            outside.insert(p);
        }
    }
    if (!outside.empty()) {
        body += std::format("\n\nlol: files changed outside {}'s set while it ran (by a command, "
                            "or by another agent): {}",
                            member->name,
                            join(std::vector<std::string>(outside.begin(), outside.end()), ", "));
    }
    if (!member->files.empty()) {
        deps_.ownership.release(member->name);
    }
    deps_.post.leave(member->name);
    const auto& u = member->agent->usage();
    auto tokens = (u.in - usage_before.in) + (u.out - usage_before.out) +
                  (u.cache_read - usage_before.cache_read);
    deps_.observer.on_agent(
        member->name, member->role, AgentPhase::done, member->agent->model(), member->files);
    {
        std::scoped_lock lock(mu_);
        member->busy = false;
        --running_;
    }
    co_return Report{std::format("agent {} · {} tok · {}\n{}",
                                 member->name,
                                 tokens,
                                 format_duration(std::chrono::steady_clock::now() - t0),
                                 body),
                     finished && finished->status == TurnEnd::Status::end_turn};
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

asio::awaitable<CallOutcome> Hive::task(const provider::ToolCall& call, const CallContext& ctx) {
    auto prompt = arg_string(call.args, "prompt");
    if (prompt.empty()) {
        co_return error(call, "task needs a prompt: the brief for the agent");
    }
    bool background = false;
    if (const auto* b = call.args.if_contains("background"); b != nullptr && b->is_bool()) {
        background = b->get_bool();
    }

    std::shared_ptr<Member> member;
    std::string brief;
    if (auto id = arg_string(call.args, "id"); !id.empty()) {
        std::scoped_lock lock(mu_);
        auto it = members_.find(id);
        if (it == members_.end()) {
            std::string names;
            for (const auto& [n, m] : members_) {
                names += names.empty() ? n : ", " + n;
            }
            co_return error(
                call, std::format("no agent {}; known: {}", id, names.empty() ? "none" : names));
        }
        if (it->second->busy) {
            co_return error(call,
                            std::format("agent {} is still running; send it mail to add to its "
                                        "brief, or wait for its report",
                                        id));
        }
        member = it->second;
        member->busy = true; // taken under the lookup lock: a second follow-up is refused
        member->cancel_requested = false;
        member->agent->clear_cancel(); // a new turn for an agent Esc stopped earlier
        brief = prompt; // it keeps its context; the follow-up is just the next user turn
    } else {
        auto spawned = co_await spawn(call.args);
        if (!spawned) {
            co_return error(call, spawned.error());
        }
        member = *spawned;
        std::string task_text = prompt;
        if (const auto* def = deps_.roles.find(member->role);
            def != nullptr && !def->body.empty()) {
            task_text = def->body + "\n\n" + prompt;
        }
        auto why = arg_string(call.args, "why");
        if (why.empty()) {
            why =
                "not stated by the coordinator: infer it from the task, and say so in your report";
        }
        auto files = member->files.empty()
                         ? std::string("none: you are read-only, report what you find")
                         : join(member->files, ", ");
        auto roster = deps_.ownership.roster(member->name);
        std::array vars{prompt::Var{"role", member->role},
                        prompt::Var{"why", why},
                        prompt::Var{"task", task_text},
                        prompt::Var{"files_owned", files},
                        prompt::Var{"roster", roster}};
        auto rendered = prompt::render(setup_.brief_template, vars);
        if (!rendered) {
            {
                std::scoped_lock lock(mu_);
                members_.erase(member->name);
            }
            deps_.ownership.release(member->name);
            deps_.post.leave(member->name);
            co_return error(call, "subagent brief: " + rendered.error().message);
        }
        brief = std::move(*rendered);
    }

    if (!background) {
        auto report = co_await run_member(member, std::move(brief));
        co_return CallOutcome{provider::ToolResult{call.id, std::move(report.text), !report.ok}};
    }
    {
        std::scoped_lock lock(mu_);
        ++background_started_;
        member->busy = true; // no follow-up may slip in before the background run starts
        if (closing_) {
            member->agent->cancel(); // admitted after shutdown's sweep: never left running
        }
    }
    auto parent = std::string(ctx.agent);
    asio::co_spawn(member->agent->strand(),
                   run_background(shared_from_this(), member, std::move(brief), parent),
                   asio::detached);
    co_return CallOutcome{provider::ToolResult{
        call.id,
        std::format("started agent {} in the background; its report arrives as mail. Follow up "
                    "with task {{id: \"{}\", prompt}} once it reports.",
                    member->name,
                    member->name)}};
}

} // namespace lol::agent
