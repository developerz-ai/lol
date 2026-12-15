#include "lol/app/init.hpp"
#include "lol/app/kv_cache.hpp"
#include "lol/app/log.hpp"
#include "lol/app/model_hub.hpp"
#include "lol/app/run.hpp"
#include "lol/config/env.hpp"
#include "lol/config/env_profile.hpp"
#include "lol/net/https_client.hpp"
#include "lol/net/proxy.hpp"
#include "lol/provider/net_transport.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/paths.hpp"
#include "lol/update/github_http.hpp"
#include "lol/update/replace.hpp"
#include "lol/update/self_update.hpp"
#include "lol/version.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/use_future.hpp>

#include <cstdlib>
#include <filesystem>
#include <print>
#include <string>
#include <thread>

namespace lol::app {

namespace {

namespace asio = boost::asio;

void print_error(std::string_view message, std::string_view fix) {
    std::println(stderr, "lol: {}", message);
    if (!fix.empty()) {
        std::println(stderr, "fix: {}", fix);
    }
}

// What `lol models` and `lol init` need of the network: one io thread, the HTTPS client with the
// environment's proxy, lol.db as the probe/catalog cache. No session, no tools, no agent.
class NetKit {
public:
    static std::expected<std::unique_ptr<NetKit>, std::string> open() {
        auto paths = store::Paths::from_env();
        if (!paths) {
            return std::unexpected(paths.error().message);
        }
        std::error_code ec;
        std::filesystem::create_directories(paths->lol_dir(), ec);
        if (ec) {
            return std::unexpected(ec.message());
        }
        auto cache_db = store::Db::open(paths->db());
        auto kv_db = store::Db::open(paths->db());
        if (!cache_db || !kv_db) {
            return std::unexpected(!cache_db ? cache_db.error().message : kv_db.error().message);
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
    }

    template <class T>
    T block_on(asio::awaitable<T> task) {
        return asio::co_spawn(io_, std::move(task), asio::use_future).get();
    }

    // The provider's model ids, its key resolved from the spec.
    std::expected<std::vector<std::string>, std::string> list(const config::Provider& p) {
        config::KeyResolver keys(config::process_env(), config::shell_runner());
        ModelHub hub({p},
                     keys,
                     HubDeps{.transport = transport_,
                             .cache = cache_,
                             .clock = clock_,
                             .gauge = gauge_,
                             .catalog = catalog_,
                             .listener = nullptr});
        auto models = block_on(hub.models(p.name));
        if (!models) {
            return std::unexpected(provider::describe(models.error()));
        }
        std::vector<std::string> ids;
        ids.reserve(models->size());
        for (const auto& m : *models) {
            ids.push_back(m.id);
        }
        return ids;
    }

    store::Db& kv() { return kv_db_; }

private:
    NetKit(store::Db cache_db, store::Db kv_db)
        : client_(options())
        , transport_(client_)
        , cache_(std::move(cache_db))
        , catalog_(transport_, cache_, clock_)
        , kv_db_(std::move(kv_db))
        , work_(asio::make_work_guard(io_))
        , thread_([this] { io_.run(); }) {}

    static net::ClientOptions options() {
        net::ClientOptions o{};
        o.proxy = net::ProxyConfig::from_env(std::getenv); // NOLINT(concurrency-mt-unsafe)
        return o;
    }

    net::HttpsClient client_;
    provider::NetTransport transport_;
    DbKvCache cache_;
    provider::SystemClock clock_;
    provider::FuelGauge gauge_;
    provider::Catalog catalog_;
    store::Db kv_db_;
    asio::io_context io_;
    asio::executor_work_guard<asio::io_context::executor_type> work_;
    std::jthread thread_; // last: joined first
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

} // namespace

int run_models(const cli::Models& models) {
    auto cfg = load_config();
    if (!cfg) {
        print_error(cfg.error().first, cfg.error().second);
        return code(Exit::config);
    }
    const auto providers = config::all_providers(*cfg, config::process_env());
    if (providers.empty()) {
        print_error("no provider configured", "run: lol init");
        return code(Exit::config);
    }
    auto kit = NetKit::open();
    if (!kit) {
        print_error(kit.error(), "");
        return code(Exit::config);
    }
    bool any = false;
    int failures = 0;
    for (const auto& p : providers) {
        if (!models.profile.empty() && p.profile != models.profile) {
            continue;
        }
        any = true;
        auto ids = (*kit)->list(p);
        if (!ids) {
            std::println(stderr, "lol: {}: {}", p.name, ids.error());
            ++failures;
            continue;
        }
        for (const auto& id : *ids) {
            std::println("{}/{}", p.name, id);
        }
    }
    if (!any) {
        print_error(std::format("no provider in profile {}", models.profile), "lol models");
        return code(Exit::config);
    }
    return failures == 0 ? 0 : code(Exit::stopped);
}

int run_init_command() {
    auto path = config::default_path(config::process_env());
    if (!path) {
        print_error(path.error().message, path.error().fix);
        return code(Exit::config);
    }
    auto kit = NetKit::open();
    if (!kit) {
        print_error(kit.error(), "");
        return code(Exit::config);
    }
    auto& k = **kit;
    auto done = run_init(
        *path,
        terminal_io(),
        [&k](const config::Provider& p) { return k.list(p); },
        [&k](std::string_view ref) -> std::expected<void, std::string> {
            if (auto ok = store::kv::set(k.kv(), "default_model", ref); !ok) {
                return std::unexpected(ok.error().message);
            }
            return {};
        });
    if (!done) {
        print_error(done.error().message, done.error().fix);
        return code(done.error().exit);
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

int run_update(const cli::Update& command) {
    auto exe = update::current_exe();
    if (!exe) {
        print_error(exe.error().message, exe.error().fix);
        return code(Exit::stopped);
    }
    update::GithubHttp http(update_client_options(), github_token());
    update::Options options{};
    options.current_version = kVersion;
    options.exe = *exe;
    options.pre = command.pre;
    auto outcome = update::self_update(options, http);
    if (!outcome) {
        print_error(outcome.error().message, outcome.error().fix);
        return code(Exit::stopped);
    }
    std::println("{}", update::describe(*outcome));
    return 0;
}

std::optional<std::string> newer_release() {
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
    auto db = store::Db::open(paths->db());
    if (!db) {
        log::warn("update check: {}", db.error().message);
        return std::nullopt;
    }
    DbUpdateKv kv(std::move(*db));
    update::GithubHttp http(update_client_options(), github_token());
    update::PassiveOptions options{};
    options.current_version = kVersion;
    options.now = std::chrono::system_clock::now();
    auto newer = update::passive_check(options, kv, http);
    if (!newer) {
        log::warn("update check: {}", newer.error().message); // offline is normal: never shown
        return std::nullopt;
    }
    return *newer;
}

} // namespace lol::app
