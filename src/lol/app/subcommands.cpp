#include "lol/app/bug_report.hpp"
#include "lol/app/connect.hpp"
#include "lol/app/guard.hpp"
#include "lol/app/init.hpp"
#include "lol/app/io_context.hpp"
#include "lol/app/kv_cache.hpp"
#include "lol/app/log.hpp"
#include "lol/app/model_choices.hpp"
#include "lol/app/model_hub.hpp"
#include "lol/app/new_release.hpp"
#include "lol/app/profiles.hpp"
#include "lol/app/provider_fix.hpp"
#include "lol/app/run.hpp"
#include "lol/app/signals.hpp"
#include "lol/app/thread.hpp"
#include "lol/app/within.hpp"
#include "lol/config/env.hpp"
#include "lol/config/env_profile.hpp"
#include "lol/config/host_order.hpp"
#include "lol/config/private_dir.hpp"
#include "lol/net/https_client.hpp"
#include "lol/net/proxy.hpp"
#include "lol/os/process.hpp"
#include "lol/provider/fuel.hpp"
#include "lol/provider/net_transport.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/paths.hpp"
#include "lol/store/process.hpp"
#include "lol/ui/format.hpp"
#include "lol/ui/markdown.hpp"
#include "lol/ui/style.hpp"
#include "lol/ui/terminal.hpp"
#include "lol/ui/text.hpp"
#include "lol/update/github_http.hpp"
#include "lol/update/replace.hpp"
#include "lol/update/self_update.hpp"
#include "lol/version.hpp"

#include <termios.h>
#include <unistd.h>

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>

#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <expected>
#include <filesystem>
#include <optional>
#include <print>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace lol::app {

namespace {

namespace asio = boost::asio;

void print_error(std::string_view message, std::string_view fix) {
    std::println(stderr, "lol: {}", message);
    if (!fix.empty()) {
        std::println(stderr, "fix: {}", fix);
    }
}

// stdout handed on in full, or the exit that says why not: a reader that closed the pipe chose
// that end (141, as a shell reports it), anything else is a failure (1). nullopt = written.
std::optional<int> stdout_failed() {
    if (std::fflush(stdout) == 0) {
        return std::nullopt;
    }
    const int err = errno;
    if (err == EPIPE) {
        return kClosedPipe;
    }
    print_error(std::format("stdout: {}", std::generic_category().message(err)), "");
    return code(Exit::stopped);
}

// For the commands that keep no log: a ~/.lol that stays open to others is said on stderr.
void close_home() {
    const auto paths = store::Paths::from_env();
    if (!paths) {
        return; // the command itself says that HOME is missing
    }
    if (const auto failed = config::close_to_others(paths->lol_dir())) {
        print_error(std::format("{} stays open to other users: {}",
                                paths->lol_dir().string(),
                                failed.message()),
                    "");
    }
}

// This machine, as the page of a sign-in names it.
std::string machine() {
    const char* user = std::getenv("USER"); // NOLINT(concurrency-mt-unsafe)
    return user == nullptr || *user == '\0' ? store::hostname()
                                            : std::format("{}@{}", user, store::hostname());
}

// `task`, cancelled by a Ctrl-C (or a TERM, a closed ssh) instead of lol dying of it, so that it
// can say how it ended. Afterwards these signals end lol again, as they did before.
template <class T>
asio::awaitable<T> until_signal(asio::awaitable<T> task) {
    const auto here = co_await asio::this_coro::executor;
    // Shared: a signal that comes as the task ends finds its handler queued, and this frame gone.
    auto stop = std::make_shared<asio::cancellation_signal>();
    asio::signal_set signals(here);
    for (const int sig : {SIGINT, SIGTERM, SIGHUP}) {
        if (!is_ignored(sig)) {
            signals.add(sig);
        }
    }
    signals.async_wait([stop](const boost::system::error_code& ec, int) {
        if (!ec) {
            stop->emit(asio::cancellation_type::terminal);
        }
    });
    co_return co_await asio::co_spawn(
        here, std::move(task), asio::bind_cancellation_slot(stop->slot(), asio::use_awaitable));
}

// What `lol models` and `lol init` need of the network: one io thread, the HTTPS client with the
// environment's proxy, lol.db as the probe/catalog cache. No session, no tools, no agent.
class NetKit {
public:
    static std::expected<std::unique_ptr<NetKit>, Error> open() {
        auto paths = store::Paths::from_env();
        if (!paths) {
            return std::unexpected(setup_error(paths.error().message, paths.error().fix));
        }
        auto cache_db = store::Db::open(paths->db()); // creates ~/.lol when it is not there
        auto kv_db = store::Db::open(paths->db());
        if (!cache_db || !kv_db) {
            return std::unexpected(db_error(!cache_db ? cache_db.error() : kv_db.error()));
        }
        return std::unique_ptr<NetKit>(new NetKit(std::move(*cache_db), std::move(*kv_db)));
    }

    NetKit(const NetKit&) = delete;
    NetKit& operator=(const NetKit&) = delete;
    NetKit(NetKit&&) = delete;
    NetKit& operator=(NetKit&&) = delete;

    ~NetKit() {
        work_.reset();
        io_.stop();
        thread_.join();
        io_.drop_pending(); // a warm() still under way
    }

    // models.dev, which a provider's first list waits for, while the user still types.
    void warm() { asio::co_spawn(io_, catalog_.warm(), asio::detached); }

    template <class T>
    T block_on(asio::awaitable<T> task) {
        return asio::co_spawn(io_, std::move(task), asio::use_future).get();
    }

    // The provider's models, its key resolved from the spec.
    std::expected<provider::CatalogResult, NoList> list(const config::Provider& p) {
        return with_hub(p, [&](ModelHub& hub) { return hub.listing(p.name); });
    }

    // Asks for a list that is too old again, for a few seconds at most.
    std::expected<void, NoList> refresh(const config::Provider& p) {
        return with_hub(p, [&](ModelHub& hub) { return bounded_refresh(hub, p.name); });
    }

    // For `lol init`, which checks the key: a list kept from an earlier key check is no proof.
    std::expected<std::vector<std::string>, NoList> live_ids(const config::Provider& p) {
        if (const auto listed = list(p); listed && listed->stale) {
            if (auto ok = refresh(p); !ok) {
                return std::unexpected(std::move(ok.error()));
            }
        }
        auto listed = ids(p);
        if (listed && config::at_openrouter(p.url)) { // which lists its models to anybody
            const auto taken =
                with_hub(p, [&](ModelHub& hub) { return known_there(transport_, hub, p.name); });
            if (!taken) {
                return std::unexpected(taken.error());
            }
        }
        return listed;
    }

    // However old the list is: `lol use` works offline.
    std::expected<std::vector<std::string>, NoList> ids(const config::Provider& p) {
        auto listed = list(p);
        if (!listed) {
            return std::unexpected(std::move(listed.error()));
        }
        std::vector<std::string> ids;
        ids.reserve(listed->models.size());
        for (auto& m : listed->models) {
            ids.push_back(std::move(m.id));
        }
        return ids;
    }

    store::Db& kv() { return kv_db_; }

    SignIn sign_in(std::function<void(std::string_view line)> say) {
        return {.find =
                    [this](const config::Provider& p) {
                        return block_on(find_sign_in(transport_, p, proxy()));
                    },
                .key =
                    [this, say = std::move(say)](const DeviceGrant& grant) {
                        auto key = block_on(until_signal(app::sign_in(transport_,
                                                                      clock_,
                                                                      grant,
                                                                      machine(),
                                                                      say,
                                                                      kAnswerWithin,
                                                                      open_in_browser)));
                        if (::isatty(STDIN_FILENO) != 0) {
                            // An Enter typed while it waited is no answer to the next question.
                            ::tcflush(STDIN_FILENO, TCIFLUSH);
                            if (!key && key.error().end == NoKey::End::stopped) {
                                std::fputc('\n', stderr); // what is said next is not behind the ^C
                            }
                        }
                        return key;
                    }};
    }

private:
    static asio::awaitable<std::expected<void, provider::Error>> bounded_refresh(ModelHub& hub,
                                                                                 std::string name) {
        constexpr std::chrono::seconds kLimit{5};
        auto refreshed = co_await within(kLimit, hub.refresh(name));
        if (refreshed) {
            co_return std::move(*refreshed);
        }
        co_return std::unexpected(
            provider::Error{.kind = provider::ErrorKind::transport,
                            .message = std::format("no model list within {}", kLimit),
                            .provider = std::move(name)});
    }

    // Whether the account behind `name`'s key refuses it. Any other trouble proves nothing.
    static asio::awaitable<std::expected<void, provider::Error>>
    known_there(provider::NetTransport& transport, ModelHub& hub, std::string name) {
        const auto at = co_await hub.endpoint(name, {});
        if (!at) {
            co_return std::unexpected(at.error());
        }
        const auto account = co_await provider::read_account(transport, *at);
        if (!account && account.error().status == 401) {
            co_return std::unexpected(provider::Error{.kind = provider::ErrorKind::http,
                                                      .status = 401,
                                                      .message = "the key was refused",
                                                      .provider = name});
        }
        co_return std::expected<void, provider::Error>{};
    }

    template <class Ask>
    auto with_hub(const config::Provider& p, Ask ask)
        -> std::expected<typename decltype(ask(std::declval<ModelHub&>()))::value_type::value_type,
                         NoList> {
        config::KeyResolver keys(config::process_env(),
                                 config::shell_runner(guard_watch(guard_ ? &*guard_ : nullptr)));
        ModelHub hub({p},
                     keys,
                     HubDeps{.transport = transport_,
                             .cache = cache_,
                             .clock = clock_,
                             .gauge = gauge_,
                             .catalog = catalog_,
                             .listener = nullptr,
                             .priced_only = false});
        auto answer = block_on(ask(hub));
        if (!answer) {
            return std::unexpected(no_list(p, std::move(answer.error()), proxy()));
        }
        if constexpr (std::is_void_v<typename decltype(answer)::value_type>) {
            return {};
        } else {
            return std::move(*answer);
        }
    }

    NetKit(store::Db cache_db, store::Db kv_db)
        : client_(options())
        , transport_(client_)
        , cache_(std::move(cache_db))
        , catalog_(transport_, cache_, clock_)
        , kv_db_(std::move(kv_db))
        , work_(asio::make_work_guard(io_))
        , thread_(start_thread([this] { io_.run(); })) {
        if (!guard_) {
            log::warn("process guard: {}; a key command may outlive a Ctrl-C", guard_.error());
        }
    }

    static net::ProxyConfig proxy() {
        return net::ProxyConfig::from_env(std::getenv); // NOLINT(concurrency-mt-unsafe)
    }

    static net::ClientOptions options() {
        net::ClientOptions o{};
        o.proxy = proxy();
        return o;
    }

    // First, before any thread exists: the guard is a fork. Without one a key command that waits
    // for input would outlive a Ctrl-C.
    std::expected<ProcessGuard, std::string> guard_ = ProcessGuard::start();
    // Declared before the client: its pooled sockets must die before their io_context.
    IoContext io_;
    net::HttpsClient client_;
    provider::NetTransport transport_;
    DbKvCache cache_;
    provider::SystemClock clock_;
    provider::FuelGauge gauge_;
    provider::Catalog catalog_;
    store::Db kv_db_;
    asio::executor_work_guard<asio::io_context::executor_type> work_;
    std::jthread thread_; // last: nothing it uses is made after it
};

std::expected<config::Config, std::pair<std::string, std::string>> load_config() {
    auto path = config::default_path(config::process_env());
    if (!path) {
        return std::unexpected(std::pair{path.error().message, path.error().fix});
    }
    if (!std::filesystem::exists(*path)) {
        return config::Config{};
    }
    auto cfg = config::load(*path);
    if (!cfg) {
        return std::unexpected(std::pair{cfg.error().message, cfg.error().fix});
    }
    return std::move(*cfg);
}

// The config's and the environment's. Empty: there is none, and stderr says so.
std::vector<config::Provider> configured_providers() {
    auto cfg = load_config();
    if (!cfg) {
        print_error(cfg.error().first, cfg.error().second);
        return {};
    }
    auto providers = config::all_providers(*cfg, config::process_env());
    if (providers.empty()) {
        print_error("no provider configured", kNoProviderFix);
    }
    return providers;
}

// The models of `p`, a line each: for a person what each costs beside it, as `/model` has it; into
// a pipe or a file the names alone, which scripts read. Whether any had a price to show.
bool print_models(const config::Provider& p, std::span<const provider::ModelInfo> models) {
    if (::isatty(STDOUT_FILENO) == 0) {
        for (const auto& m : models) {
            std::println("{}/{}", p.name, m.id);
        }
        return false;
    }
    std::size_t widest = 0;
    for (const auto& m : models) {
        widest = std::max(widest, ui::text::width(m.id));
    }
    bool priced = false;
    for (const auto& m : models) {
        ui::ModelChoice choice{.model = m.id};
        set_price(choice, m, p.url);
        const auto price = ui::price_text(choice);
        priced = priced || !price.empty();
        const auto room = price.empty() ? 0 : widest - ui::text::width(m.id) + 3;
        std::println("{}/{}{}{}", p.name, m.id, std::string(room, ' '), price);
    }
    return priced;
}

} // namespace

int run_models(const cli::Models& models) {
    close_home();
    const auto providers = configured_providers();
    if (providers.empty()) {
        return code(Exit::config);
    }
    auto kit = NetKit::open();
    if (!kit) {
        print_error(kit.error().message, kit.error().fix);
        return code(Exit::config);
    }
    bool any = false;
    int failures = 0;
    std::vector<config::Provider> old;
    for (const auto& p : providers) {
        if (!models.profile.empty() && p.profile != models.profile) {
            continue;
        }
        any = true;
        auto listed = (*kit)->list(p);
        if (!listed) {
            print_error(std::format("{}: {}", p.name, listed.error().why), listed.error().fix());
            ++failures;
            continue;
        }
        const bool priced = print_models(p, listed->models);
        if (const auto failed = stdout_failed()) { // before the age, as a terminal shows both
            return *failed;
        }
        std::println(stderr,
                     "{}: {} models, updated {}{}{}",
                     p.name,
                     listed->models.size(),
                     ui::show::ago(std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now() - listed->fetched)),
                     priced ? " · $ in / out per M" : "",
                     listed->stale ? "; asking again" : "");
        if (listed->stale) {
            old.push_back(p);
        }
    }
    for (const auto& p : old) { // after every list is out: nobody waits for this
        if (auto ok = (*kit)->refresh(p); !ok) {
            std::println(stderr, "lol: {}: the old list stays: {}", p.name, ok.error().why);
        }
    }
    if (!any) {
        print_error(std::format("no provider in profile {}", models.profile), "lol models");
        return code(Exit::config);
    }
    return failures == 0 ? 0 : code(Exit::stopped);
}

int run_use(const cli::Use& use) {
    close_home();
    const auto providers = configured_providers();
    if (providers.empty()) {
        return code(Exit::config);
    }
    auto kit = NetKit::open();
    if (!kit) {
        print_error(kit.error().message, kit.error().fix);
        return code(Exit::config);
    }
    auto& k = **kit;
    const auto done =
        use.profile.empty()
            ? show_profiles(providers, k.kv())
            : use_profile(use.profile, providers, k.kv(), [&k](const auto& p) { return k.ids(p); });
    if (!done) {
        print_error(done.error().message, done.error().fix);
        return code(done.error().exit);
    }
    std::println("{}", *done);
    return 0;
}

int run_init_command(const cli::Init& init, bool goes_on) {
    close_home();
    auto path = config::default_path(config::process_env());
    if (!path) {
        print_error(path.error().message, path.error().fix);
        return code(Exit::config);
    }
    auto kit = NetKit::open();
    if (!kit) {
        print_error(kit.error().message, kit.error().fix);
        return code(Exit::config);
    }
    auto& k = **kit;
    auto saved = store::kv::get(k.kv(), "default_model");
    if (!saved) {
        print_error(saved.error().message, saved.error().fix);
        return code(Exit::config);
    }
    const auto from_env = config::all_providers({}, config::process_env());
    if (from_env.empty() || !init.url.empty()) {
        k.warm();
    }
    auto io = terminal_io();
    if (goes_on) {
        io.next = "starting lol";
    }
    if (::isatty(STDIN_FILENO) == 0) { // nobody to ask: a second `lol init` would end the same way
        io.unattended =
            init.url.empty()
                ? Error{.exit = Exit::stopped,
                        .message = "init cancelled; nothing saved",
                        .fix = "run it in a terminal; a script needs no init, only a key: export "
                               "ANTHROPIC_API_KEY=… (or OPENAI_API_KEY, OPENROUTER_API_KEY, "
                               "ZAI_API_KEY)"}
                : Error{.exit = Exit::stopped,
                        .message = "there is no terminal to type the answer in; nothing saved",
                        .fix = std::format("run it in a terminal (over ssh: ssh -t): lol {} {}{}{}",
                                           init.connect ? "connect" : "init",
                                           init.url,
                                           init.profile.empty() ? "" : " ",
                                           init.profile)};
    }
    const ListModels list_models = [&k](const config::Provider& p) { return k.live_ids(p); };
    const SaveDefault save_default =
        [&k](std::string_view ref) -> std::expected<void, std::string> {
        auto ok = ref.empty() ? store::kv::erase(k.kv(), "default_model")
                              : store::kv::set(k.kv(), "default_model", ref);
        if (!ok) {
            return std::unexpected(ok.error().message);
        }
        return {};
    };
    const auto sign_in = k.sign_in(io.say);
    const auto done =
        init.url.empty()
            ? run_init(*path, io, list_models, save_default, saved->value_or(""), from_env, sign_in)
            : init_url(*path,
                       init.url,
                       io,
                       list_models,
                       save_default,
                       sign_in,
                       init.connect ? std::optional{Connect{.profile = init.profile,
                                                            .current_default = saved->value_or("")}}
                                    : std::nullopt);
    if (!done) {
        print_error(done.error().message, done.error().fix);
        return code(done.error().exit);
    }
    return 0;
}

std::optional<int> set_up_first() {
    const auto env = config::process_env();
    const auto path = config::default_path(env);
    std::error_code unknown; // then the session says what is wrong with it
    if (!path || std::filesystem::exists(*path, unknown) || unknown ||
        !config::all_providers({}, env).empty()) {
        return std::nullopt;
    }
    std::println(stderr, "lol needs a model provider. This is asked once:");
    const int status = run_init_command({}, true);
    return status == 0 ? std::nullopt : std::optional{status};
}

int run_bug(const cli::Bug& bug, const std::filesystem::path& cwd) {
    for (const auto& line : file_bug_report({.text = bug.text, .cwd = cwd})) {
        std::println("{}", line);
    }
    return 0;
}

net::ClientOptions update_client_options() {
    net::ClientOptions o{};
    o.proxy = net::ProxyConfig::from_env(std::getenv); // NOLINT(concurrency-mt-unsafe)
    o.connect_timeout = std::chrono::seconds{10};
    return o;
}

std::optional<std::string> github_token() {
    const char* token = std::getenv("GITHUB_TOKEN"); // NOLINT(concurrency-mt-unsafe)
    if (token == nullptr || *token == '\0') {
        return std::nullopt;
    }
    return std::string{token};
}

// Whether this process now ends after `limit` seconds, whatever holds it: each of its waits has a
// timeout, but a server that sends a byte now and then keeps them all from passing. The kernel does
// it, and what is half written goes with the next update.
bool ends_after(std::string_view limit) {
    unsigned seconds = 0;
    const auto [end, ec] = std::from_chars(limit.data(), limit.data() + limit.size(), seconds);
    if (ec != std::errc{} || end != limit.data() + limit.size() || seconds == 0 ||
        std::signal(SIGALRM, SIG_DFL) == SIG_ERR) {
        return false;
    }
    (void)::alarm(seconds);
    return true;
}

int run_update(const cli::Update& command) {
    const auto unasked = config::process_env()(update::kUnaskedEnv);
    if (unasked && !ends_after(*unasked)) {
        print_error(std::format("{} is for lol itself", update::kUnaskedEnv),
                    std::format("unset {}", update::kUnaskedEnv));
        return code(Exit::config);
    }
    auto exe = update::current_exe();
    if (!exe) {
        print_error(exe.error().message, exe.error().fix);
        return code(Exit::stopped);
    }
    update::GithubHttp http(update_client_options(), github_token());
    update::Options options{};
    options.current_version = kVersion;
    options.exe = *exe;
    options.running = os::running_file().value_or(*exe);
    options.pre = command.pre;
    options.unasked = unasked.has_value();
    options.say = [](std::string_view line) { std::println(stderr, "{}", line); };
    auto outcome = update::self_update(options, http);
    if (!outcome) {
        print_error(outcome.error().message, outcome.error().fix);
        return code(Exit::stopped);
    }
    const auto told = update::describe(*outcome); // release notes may end without a newline
    if (::isatty(STDOUT_FILENO) == 0) {
        std::print("{}{}", told, told.ends_with('\n') ? "" : "\n");
        return 0;
    }
    const auto* const no_color = std::getenv("NO_COLOR"); // NOLINT(concurrency-mt-unsafe)
    const auto* const term = std::getenv("TERM");         // NOLINT(concurrency-mt-unsafe)
    const ui::Style style{.color = ui::color_enabled(true, no_color, term)};
    const auto width = ui::terminal_size(STDOUT_FILENO).value_or(ui::Size{}).cols;
    for (const auto& line : ui::render_markdown(told, width, style)) {
        std::println("{}", line);
    }
    return 0;
}

namespace {

// The passive check's GitHub client: unauthenticated (a background check never sends
// GITHUB_TOKEN; its answer is cached 24 h, far under the anonymous rate limit), and
// cancellable from another thread, so leaving the REPL never waits on the network.
class PassiveHttp final : public update::Http {
public:
    PassiveHttp() : client_(options()) {}

    PassiveHttp(const PassiveHttp&) = delete;
    PassiveHttp& operator=(const PassiveHttp&) = delete;
    PassiveHttp(PassiveHttp&&) = delete;
    PassiveHttp& operator=(PassiveHttp&&) = delete;
    ~PassiveHttp() override = default;

    // Any thread: the request in flight ends now (net honours terminal cancellation in DNS,
    // connect, TLS and reads), and later ones fail at once.
    void cancel() {
        cancelled_ = true;
        asio::post(io_, [this] { signal_.emit(asio::cancellation_type::terminal); });
    }

    [[nodiscard]] std::expected<std::string, update::Error> get(const std::string& url,
                                                                std::size_t max_bytes) override {
        const std::string shown = url.substr(0, url.find('?'));
        auto fail = [&](std::string why) {
            return std::unexpected(update::Error{.code = update::Code::network,
                                                 .message = std::format("GET {}: {}", shown, why),
                                                 .fix = {}});
        };
        net::Request request{.method = net::Method::get, .url = url};
        request.headers.push_back({.name = "Accept", .value = "application/vnd.github+json"});
        request.headers.push_back({.name = "X-GitHub-Api-Version", .value = "2022-11-28"});
        request.idle_timeout = std::chrono::seconds{10};
        std::optional<std::expected<net::Response, net::Error>> result;
        std::exception_ptr thrown;
        asio::co_spawn(io_,
                       fetch(&client_, std::move(request), &cancelled_, &result),
                       asio::bind_cancellation_slot(
                           signal_.slot(), [&](std::exception_ptr e) { thrown = std::move(e); }));
        io_.restart();
        io_.run();
        if (thrown || !result) {
            return fail("request did not finish");
        }
        if (!*result) {
            return fail((*result).error().message);
        }
        const auto& response = **result;
        if (response.status != 200) {
            return fail(std::format("HTTP {}", response.status));
        }
        if (response.body.size() > max_bytes) {
            return fail(std::format("body is over {} bytes", max_bytes));
        }
        return response.body;
    }

private:
    static net::ClientOptions options() {
        auto o = update_client_options();
        o.max_body = std::size_t{1} << 20U; // a release JSON is a few KB
        return o;
    }

    // A plain coroutine, not a capturing lambda: the frame owns its parameters. A cancel()
    // that ran before this started is seen here (its signal had no handler to reach yet).
    static asio::awaitable<void>
    fetch(net::HttpsClient* client,
          net::Request request,
          const std::atomic<bool>* cancelled,
          std::optional<std::expected<net::Response, net::Error>>* out) {
        if (cancelled->load()) {
            out->emplace(std::unexpected(net::make_error(net::Code::cancelled, "cancelled")));
            co_return;
        }
        out->emplace(co_await client->request(std::move(request)));
    }

    // Declared before the client: the client's sockets must die before their io_context.
    asio::io_context io_;
    net::HttpsClient client_;
    asio::cancellation_signal signal_;
    std::atomic<bool> cancelled_{false};
};

} // namespace

std::optional<std::string> update_line(const std::stop_token& stop) {
    const std::string name{update::kNoCheckEnv};
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read before any thread of lol writes the env
    if (update::passive_check_disabled(std::getenv(name.c_str()))) {
        return std::nullopt;
    }
    auto paths = store::Paths::from_env();
    if (!paths) {
        log::warn("update check: {}", paths.error().message);
        return std::nullopt;
    }
    // A check that finds lol.db busy waits for the next start; a REPL that closes waits for this.
    auto db = store::Db::open(paths->db(), std::chrono::seconds{1});
    if (!db) {
        log::warn("update check: {}", db.error().message);
        return std::nullopt;
    }
    DbUpdateKv kv(std::move(*db));
    PassiveHttp http;
    const std::stop_callback cancel_on_stop(stop, [&http] { http.cancel(); });
    update::PassiveOptions options{};
    options.current_version = kVersion;
    options.now = std::chrono::system_clock::now();
    const auto exe = update::current_exe();
    if (!exe) {
        log::warn("update: {}", exe.error().message); // then nothing is installed
    }
    return new_release_line(options, exe.value_or(std::filesystem::path{}), kv, http, stop);
}

} // namespace lol::app
