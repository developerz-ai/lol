#include "lol/app/new_release.hpp"

#include "lol/agent/history.hpp"
#include "lol/app/command.hpp"
#include "lol/app/log.hpp"
#include "lol/config/env.hpp"
#include "lol/ui/format.hpp"
#include "lol/update/replace.hpp"
#include "lol/update/semver.hpp"
#include "lol/version.hpp"

#include <array>
#include <chrono>
#include <compare>
#include <expected>
#include <format>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::app {

namespace {

// For the slowest line that still gets there; a server that says nothing ends it long before.
constexpr std::chrono::minutes kInstallTimeout{30};
constexpr std::chrono::seconds kVersionTimeout{10};
// Asked while the user waits for an answer; it takes a few ms.
constexpr std::chrono::seconds kAskTimeout{2};

// All that `lol update` needs of lol's environment. No key, and no GITHUB_TOKEN: nobody asked lol
// to send it.
std::vector<std::string> update_env() {
    std::vector<std::string> env{std::format("{}=1", update::kUnaskedEnv)};
    const auto ours = config::process_env();
    for (const std::string_view name : {"HTTPS_PROXY",
                                        "https_proxy",
                                        "ALL_PROXY",
                                        "all_proxy",
                                        "NO_PROXY",
                                        "no_proxy",
                                        "SSL_CERT_FILE",
                                        "SSL_CERT_DIR"}) {
        if (const auto value = ours(name)) {
            env.push_back(std::format("{}={}", name, *value));
        }
    }
    return env;
}

struct Failure {
    std::string why;
    bool cut_off = false; // by lol, as it closes: it did not fail by itself
};

// `<exe> <arg>`: what it printed, or why it failed.
std::expected<std::string, Failure> run_lol(const std::filesystem::path& exe,
                                            std::string arg,
                                            std::chrono::milliseconds timeout,
                                            const CommandOwner& owner) {
    const std::array argv{exe.string(), std::move(arg)};
    auto ran = run_command(argv, "/", timeout, owner);
    if (!ran) {
        return std::unexpected(
            Failure{.why = std::move(ran.error()), .cut_off = owner.stop.stop_requested()});
    }
    if (ran->exit != 0) {
        return std::unexpected(Failure{
            .why = std::format("{} {}: exit {}: {}", argv[0], argv[1], ran->exit, ran->err)});
    }
    return std::move(ran->out);
}

// The version of the lol at `exe`, as it says it.
std::expected<std::string, Failure> version_at(const std::filesystem::path& exe,
                                               std::chrono::milliseconds timeout,
                                               const std::stop_token& stop = {}) {
    const auto said =
        run_lol(exe, "--version", timeout, {.stop = stop, .env = std::vector<std::string>{}});
    if (!said) {
        return std::unexpected(said.error());
    }
    constexpr std::string_view kName = "lol ";
    const auto line = agent::first_line(*said);
    if (!line.starts_with(kName)) {
        return std::unexpected(
            Failure{.why = std::format("{} --version says {}", exe.string(), line)});
    }
    return std::string{line.substr(kName.size())};
}

// Updates the lol at `exe`; the version that is there now, asked of it: the release may be a later
// one than the check saw.
std::expected<std::string, Failure>
install(const std::filesystem::path& exe, std::string_view current, const std::stop_token& stop) {
    const auto updated =
        run_lol(exe, "update", kInstallTimeout, {.stop = stop, .env = update_env()});
    if (!updated) {
        update::remove_stale_stages(exe.parent_path()); // killed, it could not do it itself
        return std::unexpected(updated.error());
    }
    log::info("update: {}", ui::show::one_line(agent::first_line(*updated))); // though lol closes
    auto version = version_at(exe, kVersionTimeout, stop);
    if (version && *version == current) {
        return std::unexpected(
            Failure{.why = std::format("after lol update, {} is still {}", exe.string(), current)});
    }
    return version;
}

} // namespace

std::optional<std::string> new_release_line(const update::PassiveOptions& check,
                                            const std::filesystem::path& exe,
                                            update::Kv& kv,
                                            update::Http& http,
                                            const std::stop_token& stop) {
    const auto newer = update::passive_check(check, kv, http);
    if (!newer) {
        log::warn("update check: {}", newer.error().message); // offline is normal: never shown
        return std::nullopt;
    }
    if (!*newer) {
        return std::nullopt;
    }
    const auto& version = **newer;
    if (!update::installs_itself(check.current_version, version, exe)) {
        return update::banner_line(version);
    }
    const auto first = update::take_try(check, version, kv);
    if (!first) {
        log::warn("update: {}", first.error().message);
    }
    if (!first || !*first) {
        return update::banner_line(version);
    }
    const auto installed = install(exe, check.current_version, stop);
    if (!installed && installed.error().cut_off) {
        if (const auto ok = update::give_back_try(kv); !ok) {
            log::warn("update: {}", ok.error().message);
        }
        return std::nullopt; // no word over a screen that closes
    }
    if (!installed) {
        log::warn("update: {}", ui::show::one_line(installed.error().why));
        return update::banner_line(version);
    }
    return update::installed_line(*installed);
}

std::optional<std::string> newer_in_place(const std::filesystem::path& exe,
                                          std::string_view current) {
    auto there = version_at(exe, kAskTimeout);
    if (!there) {
        log::warn("update: {}", ui::show::one_line(there.error().why));
        return std::nullopt;
    }
    const auto theirs = update::parse_semver(*there);
    const auto ours = update::parse_semver(current);
    if (!theirs || !ours || std::is_lteq(update::compare(*theirs, *ours))) {
        return std::nullopt;
    }
    return std::move(*there);
}

Error db_error(store::Error error, std::string_view again) {
    if (error.code == store::Code::newer_schema) {
        const auto exe = update::current_exe();
        if (!exe) {
            log::warn("update: {}", exe.error().message);
        } else if (const auto version = newer_in_place(*exe, kVersion)) {
            error.fix = std::format("lol is {} now: {}", *version, again);
        }
    }
    return setup_error(std::move(error.message), std::move(error.fix));
}

} // namespace lol::app
