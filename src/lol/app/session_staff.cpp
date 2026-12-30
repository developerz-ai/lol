#include "lol/app/init.hpp"
#include "lol/app/log.hpp"
#include "lol/app/redact.hpp"
#include "lol/app/session.hpp"
#include "lol/app/within.hpp"
#include "lol/config/env.hpp"
#include "lol/config/env_profile.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/sessions.hpp"
#include "lol/tools/mcp/config.hpp"
#include "lol/tools/workers.hpp"
#include "lol/ui/sources.hpp"

#include <boost/json/serialize.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
#include <format>
#include <future>
#include <iterator>
#include <stop_token>
#include <utility>

namespace lol::app {

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kDefaultModelKey = "default_model";
constexpr std::string_view kAllOnMainKey = "all_on_main"; // "from now on just X"
// How long a run waits for auto staff's picks when a list or the scores were never read before. The
// staff belongs in the first request, but a slow provider does not hold it: later picks join the
// run (adopt_late_picks).
constexpr auto kPicksWait = std::chrono::seconds{1};

} // namespace

std::expected<void, Error> Session::choose_models() {
    std::string wanted = launch_.run.model;
    if (resuming()) {
        // Picked first: its own model needs no default, so no provider has to list its models.
        auto chosen = choose_resumed();
        if (!chosen) {
            return std::unexpected(std::move(chosen.error()));
        }
        session_id_ = chosen->id;
        follow_session_cwd(*chosen);
        if (wanted.empty() && !models_->provider_of(chosen->model).empty()) {
            if (listed_no_more(chosen->model)) {
                resumed_model_gone_ = true;
                warnings_.push_back(std::format(
                    "{} is no longer listed by its provider: going on with the default model",
                    chosen->model));
            } else {
                wanted = chosen->model;
            }
        }
    }
    const bool by_default = wanted.empty();
    std::string stored;
    {
        const std::scoped_lock lock(db_mutex_); // the probe for the forge may be writing
        stored = store::kv::get(*db_, kDefaultModelKey).value_or(std::nullopt).value_or("");
    }
    const auto here = [&](const std::string& model) { // its provider is configured
        const auto ref = split_ref(model);
        return ref && std::ranges::contains(providers_, ref->provider, &config::Provider::name);
    };
    if (by_default) {
        wanted = stored;
    } else if (main_model_.empty() && here(stored)) {
        main_model_ = stored; // `-m opus` is the one of the profile in use
    }
    if (const auto ref = split_ref(wanted); by_default && ref && !here(wanted)) {
        // Nobody typed it, so it is no typo, and what looks like it is another account.
        const auto& profile = providers_.front().profile;
        return std::unexpected(setup_error(
            std::format("your default model is {}, and {} is not set up in this terminal",
                        wanted,
                        ref->provider),
            std::format("lol use {} (or set its key again)",
                        profile.empty() ? "default" : profile)));
    }
    if (here(wanted) && !wanted.contains(' ')) { // "openrouter/a then b", "…, fastest": words
        main_model_ = wanted;
    } else {
        // Fuzzy `-m opus`, or no default yet: match against what the providers list.
        const auto names = wanted.empty() ? std::vector<std::string>{} : std::vector{wanted};
        const auto listing = models_->list({}, names);
        const auto& listed = listing.providers;
        if (listed.empty() && !listing.failed.empty()) {
            // One that works is enough: the fix is for the first, which lol would start on.
            std::string why;
            for (const auto& failed : listing.failed) {
                why += (why.empty() ? "" : "; ") + failed.line;
            }
            return std::unexpected(
                setup_error("no provider answered: " + why, listing.failed.front().fix));
        }
        if (!wanted.empty()) {
            // `-m "glm 5.1 then openrouter/z-ai/glm-5.1"`: the first, with the rest as fallbacks.
            auto chain = models_->match_chain(wanted, listing);
            if (!chain) {
                return std::unexpected(setup_error(chain.error().message, chain.error().fix));
            }
            main_model_ = chain->front();
            if (auto used = models_->use_chain(*chain); !used) {
                return std::unexpected(setup_error(used.error().message, used.error().fix));
            }
        } else {
            // The first provider that lists anything: an empty catalog is skipped, not fatal.
            const auto first = std::ranges::find_if(
                listed, [](const config::CatalogProvider& cp) { return !cp.models.empty(); });
            if (first == listed.end()) {
                return std::unexpected(
                    setup_error("no provider lists any model",
                                "load one on a server of your own (ollama pull <model>), or add "
                                "another provider: lol init"));
            }
            std::vector<std::string> ids;
            for (const auto& m : first->models) {
                ids.push_back(m.id);
            }
            main_model_ = first->name + "/" + suggest_default(ids);
        }
    }
    // A resumed session may go on with another model: resume_model() checks the one it uses.
    if (!resuming() || !launch_.run.model.empty()) {
        if (auto ok = models_->check_price(main_model_); !ok) {
            return ok;
        }
    }
    // While the user types: the first request finds its connection open (16 § Startup).
    if (const auto ref = split_ref(main_model_)) {
        const auto provider = std::ranges::find(providers_, ref->provider, &config::Provider::name);
        if (provider != providers_.end() && !provider->url.empty()) {
            prewarm_.emplace(*http_client_, io_, provider->url);
        }
    }
    return {};
}

void Session::open_staff() {
    staff_board_ = std::make_unique<agent::StaffBoard>(
        agent::Staff::all(main_model_),
        models_->resolver(),
        [this](const agent::Staff& s, bool just) { return save_default(s.main, just); });
    // "X then Y orchestrates": main's fallbacks are its ref's chain, as `/model X then Y` sets.
    staff_board_->chain_main(
        [this](std::span<const std::string> refs) -> std::expected<void, std::string> {
            if (auto used = models_->use_chain(refs); !used) {
                return std::unexpected(used.error().message);
            }
            return {};
        });
    staff_board_->rates_from(
        [this](std::string_view ref) -> std::optional<agent::StaffBoard::Rate> {
            const auto split = split_ref(ref);
            const auto price =
                split ? catalog_->run_price(split->provider, split->model) : std::nullopt;
            if (!price) {
                return std::nullopt;
            }
            // The list says how it is billed, or the provider's address does.
            const auto info = catalog_->find(split->provider, split->model);
            std::string billing = info ? info->billing : std::string{};
            if (const auto known = hub_->providers(); billing.empty()) {
                const auto at = std::ranges::find(*known, split->provider, &config::Provider::name);
                billing = at != known->end() ? provider::billing_at(at->url) : std::string_view{};
            }
            return agent::StaffBoard::Rate{.price = agent::price_at_mix(price->cap),
                                           .paid_for = billing == "subscription"};
        });
    for (const auto& message : history_) { // resumed: what the user said before
        if (message.role == provider::Role::user) {
            staff_board_->heard(agent::typed_in(provider::text_of(message), library_));
        }
    }
    // Picks saved by a run with auto staff on are not taken up while it is off.
    if (auto_staff_on_ && resumed_picks_ && resumed_picks_->main &&
        resumed_picks_->main->ref == main_model_ && picks_in_profile(*resumed_picks_, providers_)) {
        staff_board_->offer(std::move(*resumed_picks_));
    }
    {
        const std::scoped_lock lock(db_mutex_);
        const auto off = store::kv::get(*db_, kAllOnMainKey);
        if (off && *off == "1") {
            staff_board_->keep_all_on_main();
        }
    }
    auto_staff_ = std::make_unique<AutoStaff>(AutoStaffDeps{.hub = *hub_,
                                                            .transport = *transport_,
                                                            .cache = *kv_cache_,
                                                            .clock = clock_,
                                                            .refresher = *refresher_});
    staffed_ = std::make_unique<StaffedModel>(
        StaffedModel::Deps{
            .model = *hub_,
            .staff = *staff_board_,
            .price = [this](std::string_view ref) -> std::optional<provider::Pricing> {
                const auto split = split_ref(ref);
                const auto price =
                    split ? catalog_->run_price(split->provider, split->model) : std::nullopt;
                return price ? std::optional{price->cap} : std::nullopt;
            },
            .notice = [this](const std::string& text) { fanout_.on_notice(text); }},
        StaffLimits::under(launch_.run.max_cost_usd));
}

std::expected<void, std::string> Session::save_default(const std::string& model, bool just) {
    const std::scoped_lock lock(db_mutex_);
    for (const auto& [key, value] : {std::pair{kDefaultModelKey, model},
                                     std::pair{kAllOnMainKey, std::string{just ? "1" : ""}}}) {
        if (auto ok = store::kv::set(*db_, key, value); !ok) {
            return std::unexpected(ok.error().message);
        }
    }
    return {};
}

namespace {

// The providers of the other profiles, for main to know what the user means by one of them. They
// are other accounts, so nothing goes there unasked.
std::string elsewhere(std::string_view main_ref, const std::vector<config::Provider>& providers) {
    const auto main = split_ref(main_ref);
    const auto mine =
        std::ranges::find(providers, main ? main->provider : "", &config::Provider::name);
    std::string names;
    std::string example;
    for (const auto& p : providers) {
        if (mine != providers.end() && p.profile != mine->profile) {
            names += (names.empty() ? "" : ", ") + p.name;
            example = example.empty() ? (p.profile.empty() ? p.name : p.profile) : example;
        }
    }
    return names.empty() ? std::string{}
                         : std::format("\n  - Other accounts, only for a model the user asks for "
                                       "there (`gpt from {}` in `task {{model}}` or "
                                       "`set_models`): {}",
                                       example,
                                       names);
}

} // namespace

agent::Environment Session::environment_for(const agent::Staff& staff, std::string brief) {
    auto env = repo_probe_.environment.valid()
                   ? repo_probe_.environment.get()
                   : block_on(agent::probe_environment(*probe_shell_, cwd_, {}, {}));
    env.model = staff.main;
    env.staff = std::move(brief) + elsewhere(staff.main, *hub_->providers());
    env.scratchpad = scratchpad().string();
    env.prs = forge_;
    for (const auto& file : data_files(repo_root_.empty() ? cwd_ : repo_root_).files) {
        env.data_files.push_back(file.path);
    }
    if (launch_.run.headless) {
        env.user = "away (`lol -p`): no answer will come, and `ask` ends the run; take what you "
                   "would recommend, ask only for what you cannot do without them";
    }
    return env;
}

std::expected<Session::Crew, Error> Session::crew_for(const agent::Staff& staff,
                                                      std::string brief) {
    auto env = environment_for(staff, std::move(brief));
    auto system = system_for(*project(), env);
    if (!system) {
        return std::unexpected(std::move(system.error()));
    }
    auto helpers = make_helpers();
    if (!helpers) {
        return std::unexpected(std::move(helpers.error()));
    }
    return Crew{
        .system = std::move(*system), .env = std::move(env), .helpers = std::move(*helpers)};
}

std::expected<void, Error> Session::ready_system() {
    if (!system_.empty()) {
        return {};
    }
    env_ = environment_for(staff(), staff_board_->brief());
    auto system = system_for(*project(), env_);
    if (!system) {
        return std::unexpected(scrubbed(std::move(system.error())));
    }
    system_ = std::move(*system);
    return {};
}

std::expected<Session::Helpers, Error> Session::make_helpers() {
    auto prompt_of = [&](std::string_view path) -> std::expected<std::string, Error> {
        auto text = library_.get(path);
        if (!text) {
            return std::unexpected(setup_error(std::format("{} is not embedded", path)));
        }
        return std::string{*text};
    };
    auto judge_md = prompt_of("prompts/judge.md");
    auto compact_md = prompt_of("prompts/compact.md");
    for (const auto* p : {&judge_md, &compact_md}) {
        if (!*p) {
            return std::unexpected(p->error());
        }
    }
    auto judge = std::make_unique<agent::Judge>(
        *staffed_,
        [this] { return staff_board_->judge_now(); },
        std::move(*judge_md),
        // To the end of a private key's body, and not of the evidence.
        [this](std::string_view text) { return scrubber_->scrub_bodies(text); });
    judge->set_session(session_secret_); // its calls go out as `judge` of this session (RT1)
    auto compactor = std::make_unique<agent::Compactor>(
        *staffed_,
        [this] { return staff_board_->compact_now(); },
        std::move(*compact_md),
        /*input_budget=*/0,
        [this](std::string agent, provider::Messages replaced) {
            return keep_replaced(std::move(agent), std::move(replaced));
        },
        [this] { return scrubber_.operator->(); });
    return Helpers{.judge = std::move(judge), .compactor = std::move(compactor)};
}

std::expected<std::string, Error> Session::system_for(const agent::ProjectContext& project,
                                                      const agent::Environment& env) const {
    const auto scratch_rel =
        scratch_dir_.lexically_relative(repo_root_.empty() ? cwd_ : repo_root_);
    auto system = agent::system_prompt(library_, env, project, scratch_rel.string());
    if (!system) {
        return std::unexpected(
            setup_error(std::format("system prompt: {}", system.error().message)));
    }
    // It names the directory, its files and the branch, and goes to every provider in use: a key
    // of one, in such a name, is not for the others.
    return scrubber_->scrub(*system);
}

std::shared_ptr<const agent::ProjectContext> Session::project() {
    return live_->now();
}

void Session::reload_at_run_start() {
    read_files(/*config=*/true);
    if (tool_settings_due_ && hive_->running() == 0) {
        apply_tool_settings();
    }
}

boost::asio::awaitable<std::string> Session::system_at_summary() {
    auto read = [this](const std::stop_token&) {
        read_files(/*config=*/false);
        auto stable = agent::split_volatile(system_).stable;
        const std::scoped_lock lock(step_mutex_);
        news_.clear();
        if (!knows_.latest().empty()) {
            knows_ = {.known = stable, .queued = {}};
        }
        return stable;
    };
    try {
        co_return co_await tools::offload(blocking_.get_executor(), std::move(read));
    } catch (const std::exception& e) {
        log::warn("{}: a summary leaves the system prompt as it was", e.what());
    }
    co_return std::string{};
}

void Session::read_files(bool config) {
    // Stamp, then read: the instruction files are stamped before discovery may read them again,
    // so an edit during that read is a reminder at main's first step.
    {
        const auto before = project();
        const std::scoped_lock lock(step_mutex_);
        edits_ = agent::imports::InstructionEdits(roots_, before->instructions);
    }
    // The config first: a key it adds is masked in everything rendered from here on, the system
    // prompt and the instruction reminders too.
    const bool new_keys = config && reload_config();
    reload_project(new_keys);
    const auto now = project();
    const std::scoped_lock lock(step_mutex_);
    // What the new discovery imports, exactly: one it dropped is no instruction any more (never
    // reminded).
    edits_.use(now->instructions);
}

void Session::reload_project(bool new_keys) {
    auto next = live_->reload();
    if (next) {
        skills_->use(next->skills);
        hive_->use(next->instructions); // the subagents spawned from here on
        hive_->use(next->skills.skills);
        tool_settings_due_ = true; // the gate commands in them
    } else if (new_keys) {
        next = project(); // the same files, a key in them now known
    } else {
        return; // nothing to read: the system prompt stays byte for byte, its cache warm
    }
    if (system_.empty()) {
        return; // the first one is still to be built, from these files
    }
    auto system = system_for(*next, env_);
    if (!system) {
        log::warn("{}: the system prompt in use stays", system.error().message);
        return;
    }
    // Only bytes that differ are a change: a touched file that says the same costs nothing.
    if (*system != system_) {
        system_ = std::move(*system);
        log::info("project files changed: the system prompt is built again");
    }
}

bool Session::reload_config() {
    if (config_watch_.changed().empty()) {
        return false;
    }
    // Said once per edit: the watch reports the next one only.
    const auto kept = [this](const std::string& why) {
        log::warn("config: {}", why);
        fanout_.on_notice(std::format("{}: lol goes on with the config it read before", why));
    };
    config::Config loaded;
    std::error_code ec;
    const bool there = fs::exists(config_path_, ec);
    if (ec) { // a parent lost its search permission: not the same as no file
        kept(std::format("{}: {}", config_path_.string(), ec.message()));
        return false;
    }
    if (there) {
        auto read = config::load(config_path_);
        if (!read) {
            kept(read.error().message);
            return false;
        }
        loaded = std::move(*read);
    }
    auto providers = config::all_providers(loaded, config::process_env());
    if (providers.empty()) {
        kept(std::format("{} leaves no provider", config_path_.string()));
        return false;
    }
    std::string search_key;
    if (loaded.search && loaded.search->url.empty() && !loaded.search->brave.empty()) {
        auto key = keys_->resolve(loaded.search->brave);
        if (!key) {
            kept(std::format("[search] brave key: {}", key.error().message));
            return false;
        }
        search_key = std::move(*key);
    }
    for (const auto& p : providers) {
        if (auto key = keys_->resolve(p.key); !key) {
            log::warn("provider {}: {}", p.name, key.error().message);
        }
    }
    // The resolver keeps every key it ever resolved: an old one stays scrubbed with the new.
    learn_keys();
    secret_env_.add(secret_env_names(providers, loaded.search));
    hub_->reconfigure(providers, loaded.fallbacks);
    providers_ = std::move(providers);
    config_ = std::move(loaded);
    search_key_ = std::move(search_key);
    tool_settings_due_ = true;
    log::info("config read again: {} providers", providers_.size());
    const auto main = split_ref(model());
    if (main && !std::ranges::contains(providers_, main->provider, &config::Provider::name)) {
        fanout_.on_notice(
            std::format("{} is no longer configured: /model picks another", main->provider));
    }
    return true;
}

void Session::apply_tool_settings() {
    tool_settings_due_ = false;
    const auto now = project();
    std::vector<std::string> gates;
    for (const auto& file : now->instructions.always()) {
        std::ranges::move(gate_commands(file.body), std::back_inserter(gates));
    }
    tool_services_->bash.gate_commands = std::move(gates);
    tool_services_->secret_env = secret_env_.names();
    auto backend = make_search();
    if (!backend) {
        log::warn("[search]: {}", backend.error());
        fanout_.on_notice(std::format("[search]: {}: web search stays as it was", backend.error()));
        return;
    }
    search_ = std::move(*backend);
    tool_services_->search = search_.get();
}

void Session::at_main_step() {
    if (adopt_late_picks()) {
        if (const auto summary = staff_board_->summary(); !summary.empty()) {
            fanout_.on_notice(summary);
        }
    }
    staff_board_->main_step();
    const std::scoped_lock lock(step_mutex_);
    tell_of_others();
    reload_mcp(); // contracts § 9: each turn boundary
    const auto reminders = main_tools_.toolbox->reminders("main");
    knows_.took(reminders->empty());
    if (!news_.empty()) {
        reminders->push(std::exchange(news_, {}));
        knows_.queued = agent::split_volatile(system_).stable;
    }
    for (auto& edit : edits_.reminders()) {
        reminders->push(scrubber_->scrub(edit.reminder));
        if (edit.text) { // as the prompt would have it
            edit.text = scrubber_->scrub(simd::valid_utf8(std::move(*edit.text)));
        }
        knows_.queued = agent::prompt_after(
            knows_.latest().empty() ? agent::split_volatile(system_).stable : knows_.latest(),
            edit);
    }
}

void Session::reload_mcp() {
    if (!mcp_->reload_if_changed(*mcp_watch_, tools::mcp::process_env())) {
        return;
    }
    log::info("mcp: configuration reloaded");
    for (const auto& line : mcp_->status()) {
        if (line.starts_with("config: ")) { // a file that broke: its servers stay as they were
            log::warn("mcp: {}", line);
        }
    }
}

std::vector<std::string> Session::mcp_status() {
    const std::scoped_lock lock(step_mutex_);
    reload_mcp();
    return mcp_->status();
}

void Session::install(Crew crew, agent::Staff staff) {
    compactors_.push_back(std::move(crew.helpers.compactor));
    judge_ = std::move(crew.helpers.judge);
    system_ = std::move(crew.system);
    env_ = std::move(crew.env);
    hive_->use(*compactors_.back());
    {
        const std::scoped_lock lock(agent_mutex_);
        main_model_ = staff.main;
    }
    const auto picks = boost::json::serialize(to_json(staff_board_->picks()));
    const std::scoped_lock lock(db_mutex_);
    if (auto ok = store::sessions::set_model(*db_, session_id_, staff.main, picks); !ok) {
        log::warn("session model: {}", ok.error().message);
    }
    staff_board_->run_on(std::move(staff));
}

void Session::ask_picks() {
    const std::scoped_lock lock(step_mutex_);
    auto main = staff_board_->base().main;
    if (picking_.valid() && picking_for_ == main) {
        return;
    }
    picking_ = start(auto_staff_->pick(main));
    picking_for_ = std::move(main);
    picks_wait_ = kPicksWait;
}

std::optional<agent::StaffPicks> Session::take_picks(bool wait) {
    const std::scoped_lock lock(step_mutex_);
    if (!picking_.valid() || picking_for_ != staff_board_->base().main) {
        return std::nullopt;
    }
    const auto limit = wait ? std::exchange(picks_wait_, {}) : std::chrono::milliseconds{};
    if (picking_.wait_for(limit) != std::future_status::ready) {
        return std::nullopt;
    }
    return picking_.get();
}

bool Session::adopt_late_picks() {
    if (!staff_board_->wants_picks()) {
        return false;
    }
    auto picks = take_picks(/*wait=*/false);
    if (!picks) {
        return false;
    }
    staff_board_->offer(std::move(*picks));
    if (!staff_board_->picks().worth_telling()) {
        return false;
    }
    main_tools_.toolbox->reminders("main")->push(scrubber_->scrub(std::format(
        "The staff was picked while you worked. From now on: {}", staff_board_->brief())));
    return true;
}

std::expected<void, Error> Session::adopt_staff() {
    bool picked = false;
    if (auto_staff_on_ && staff_board_->wants_picks()) {
        ask_picks();
        if (auto picks = take_picks(/*wait=*/true)) {
            staff_board_->offer(std::move(*picks));
            picked = staff_board_->picks().worth_telling();
        }
    }
    auto wanted = staff_board_->base();
    if (!picked && wanted == staff()) {
        return {};
    }
    if (auto ok = models_->check_price(wanted.main); !ok) {
        return ok;
    }
    auto crew = crew_for(wanted, staff_board_->brief());
    if (!crew) {
        return std::unexpected(scrubbed(std::move(crew.error())));
    }
    install(std::move(*crew), std::move(wanted));
    return {};
}

std::expected<void, Error> Session::switch_model(const std::string& ref) {
    if (auto ok = models_->check_price(ref); !ok) {
        return ok;
    }
    auto staff = agent::Staff::all(ref);
    auto crew = crew_for(staff, staff.line());
    if (!crew) {
        return std::unexpected(scrubbed(std::move(crew.error())));
    }
    // Saves the default and moves every role, or changes nothing.
    if (auto ok = save_default(ref, false); !ok) {
        return std::unexpected(Error{.exit = Exit::stopped, .message = ok.error(), .fix = {}});
    }
    staff_board_->main_is(ref);
    install(std::move(*crew), std::move(staff));
    if (auto open = unfinished()) { // the user's pick also goes for a run that had its own
        open->model.clear();
        set_unfinished(std::move(open));
        save_work();
    }
    return {};
}

void Session::refresh_list(const std::string& provider) {
    refresher_->want(provider, [this, provider] { return hub_->refresh(provider); });
}

void Session::typing() {
    const auto ref = prewarm_ ? split_ref(model()) : std::nullopt;
    if (!ref) {
        return;
    }
    const auto providers = hub_->providers(); // not providers_: a run may read the config again
    const auto it = std::ranges::find(*providers, ref->provider, &config::Provider::name);
    if (it != providers->end() && !it->url.empty()) {
        prewarm_->again(it->url);
    }
}

std::string Session::model() const {
    const std::scoped_lock lock(agent_mutex_);
    return main_model_;
}

provider::ScoreIndex Session::scores() {
    auto index = block_on(within(kPicksWait, auto_staff_->scores()));
    return index && *index ? std::move(**index) : provider::ScoreIndex{};
}

std::vector<FileCommand> Session::file_commands() {
    const auto now = project();
    std::vector<FileCommand> out;
    for (const auto& c : now->commands.commands) {
        out.push_back({.name = c.name, .takes = c.argument_hint, .does = c.description});
    }
    for (const auto& s : now->skills.skills) {
        if (!std::ranges::contains(out, s.name, &FileCommand::name)) {
            out.push_back({.name = s.name, .takes = {}, .does = s.description, .skill = true});
        }
    }
    std::ranges::sort(out, {}, [](const FileCommand& c) { // commands, then skills
        return std::pair{c.skill, std::string_view{c.name}};
    });
    return out;
}

std::vector<std::string> Session::command_names() {
    const auto now = project();
    auto names = skills_->names();
    for (const auto& command : now->commands.commands) {
        names.push_back(command.name);
    }
    std::ranges::sort(names);
    const auto twice = std::ranges::unique(names);
    names.erase(twice.begin(), twice.end());
    return names;
}

bool Session::has_instructions() const {
    const auto root = (repo_root_.empty() ? cwd_ : repo_root_).string() + "/";
    const auto now = live_->now();
    return std::ranges::any_of(now->instructions.always(),
                               [&](const auto& file) { return file.path.starts_with(root); });
}

std::optional<double> Session::price(std::string_view model_ref,
                                     const provider::Usage& usage) const {
    const auto ref = split_ref(model_ref);
    if (!ref) {
        return std::nullopt;
    }
    const auto price = catalog_->run_price(ref->provider, ref->model);
    return price ? provider::cost_of(usage, price->shown) : std::nullopt;
}

std::int64_t Session::context_window(std::string_view model_ref) const {
    return hub_->known_limits(model_ref).window;
}

RunBoard::Served Session::served(std::string_view model_ref) const {
    RunBoard::Served out{.window = context_window(model_ref)};
    if (const auto ref = split_ref(model_ref)) {
        if (const auto info = catalog_->find(ref->provider, ref->model)) {
            out.by = ui::served_by(info->billing, info->source);
        }
    }
    return out;
}

} // namespace lol::app
