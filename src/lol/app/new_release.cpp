#include "lol/app/new_release.hpp"

#include "lol/agent/history.hpp"
#include "lol/app/command.hpp"
#include "lol/app/log.hpp"
#include "lol/app/worktree_git.hpp"
#include "lol/config/env.hpp"
#include "lol/tools/process.hpp"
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
#include <system_error>
#include <utility>
#include <vector>

namespace lol::app {

namespace {

// For the slowest line that still gets there; a server that says nothing ends it long before. The
// update holds itself to it as well: after a kill -9 of lol it goes on alone.
constexpr std::chrono::minutes kInstallTimeout{30};
constexpr std::chrono::seconds kVersionTimeout{10};
// Asked while the user waits for an answer; it takes a few ms.
constexpr std::chrono::seconds kAskTimeout{2};

// All that `lol update` needs of lol's environment. No key, and no GITHUB_TOKEN: nobody asked lol
// to send it.
std::vector<std::string> update_env() {
    std::vector<std::string> env{
        std::format("{}={}", update::kUnaskedEnv, std::chrono::seconds{kInstallTimeout}.count())};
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
            .why =
                std::format("{} {}: exit {}: {}", argv[0], argv[1], ran->exit, ran->err.shown())});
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

bool is_newer(std::string_view version, std::string_view current) {
    const auto theirs = update::parse_semver(version);
    const auto ours = update::parse_semver(current);
    return theirs && ours && std::is_gt(update::compare(*theirs, *ours));
}

// Updates the lol at `exe`; the version that is there now.
std::expected<std::string, Failure>
install(const std::filesystem::path& exe, std::string_view current, const std::stop_token& stop) {
    const auto updated =
        run_lol(exe, "update", kInstallTimeout, {.stop = stop, .env = update_env()});
    if (!updated) {
        update::remove_stale_stages(exe.parent_path()); // killed, it could not do it itself
    }
    if (!updated && updated.error().cut_off) {
        return std::unexpected(updated.error());
    }
    // Asked of it: the release may be a later one than the check saw, and an update that failed may
    // have found that somebody else's was quicker.
    const auto there = version_at(exe, kVersionTimeout, stop);
    const bool newer = there && is_newer(*there, current);
    if (updated || newer) { // though lol closes now
        log::info("update: {}",
                  ui::show::one_line(updated ? agent::first_line(*updated)
                                             : std::string_view{updated.error().why}));
    }
    if (newer) {
        return *there;
    }
    if (!updated || !there) {
        return std::unexpected(!updated ? updated.error() : there.error());
    }
    return std::unexpected(
        Failure{.why = std::format("after lol update, {} is still {}", exe.string(), *there)});
}

// What starts the lol at `exe` in the shell this one was started from: `lol`, unless that is
// another one there, or none.
std::string command_of(const std::filesystem::path& exe) {
    const auto on_path = tools::find_program("lol");
    std::error_code unknown; // then its path is right in any case
    return !on_path.empty() && std::filesystem::equivalent(on_path, exe, unknown)
               ? std::string{"lol"}
               : worktrees::shell_word(exe.string());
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
    const auto mine = update::take_try(check, version, exe, kv);
    if (!mine) {
        log::warn("update: {}", mine.error().message);
    }
    if (!mine || !*mine) {
        return update::banner_line(version);
    }
    const auto installed = install(exe, check.current_version, stop);
    if (!installed && installed.error().cut_off) {
        if (const auto ok = update::give_back_try(**mine, kv); !ok) {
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

std::optional<NewerLol> newer_in_place(const std::filesystem::path& exe, std::string_view current) {
    auto there = version_at(exe, kAskTimeout);
    if (!there) {
        log::warn("update: {}", ui::show::one_line(there.error().why));
        return std::nullopt;
    }
    if (!is_newer(*there, current)) {
        return std::nullopt;
    }
    return NewerLol{.version = std::move(*there), .command = command_of(exe)};
}

Error db_error(store::Error error, const WayOn& way_on) {
    if (error.code == store::Code::newer_schema) {
        const auto exe = update::current_exe();
        if (!exe) {
            log::warn("update: {}", exe.error().message);
        } else if (const auto newer = newer_in_place(*exe, kVersion)) {
            error.fix = std::format("lol is {} now: {}",
                                    newer->version,
                                    way_on ? way_on(newer->command) : "run it again");
        }
    }
    return setup_error(std::move(error.message), std::move(error.fix));
}

} // namespace lol::app
