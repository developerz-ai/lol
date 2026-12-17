#pragma once

#include "lol/agent/staffing.hpp"
#include "lol/agent/toolset.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Roles → models (docs/idea/04 § /model, contracts § 5).
namespace lol::agent {

struct Staff {
    std::string main;
    std::vector<std::string> worker; // several → round-robin across parallel workers
    std::string explore;
    std::string judge;
    std::string compact;
    std::string plan{};

    // Every role on one model.
    [[nodiscard]] static Staff all(const std::string& model) {
        return {.main = model,
                .worker = {model},
                .explore = model,
                .judge = model,
                .compact = model,
                .plan = model};
    }

    // `opus + glm`: the status line's staff summary.
    [[nodiscard]] std::string line() const;

    friend bool operator==(const Staff&, const Staff&) = default;
};

// Resolves a plain-words ref ("glm 5.4", "kimi k3 from moonshot") against the catalog; slice
// 03's fuzzy refs implement it.
class ModelResolver {
public:
    virtual ~ModelResolver() = default;
    [[nodiscard]] virtual std::expected<std::string, std::string>
    resolve(std::string_view ref) const = 0;
};

// The refs in a `model` argument: several workers come as one comma-separated string.
[[nodiscard]] std::vector<std::string> model_refs(std::string_view text);

// Who runs on what, the one place that says so: the user's words first, then lol's own picks
// (staffing.hpp) for the roles the words leave open, else the main model. Read by every agent's
// strand, written by set_models, `/model` and the session.
class StaffBoard {
public:
    // Saves the default: its main model, and whether the user wants every role on it ("just X").
    using Persist = std::function<std::expected<void, std::string>(const Staff&, bool just)>;

    StaffBoard(Staff base, const ModelResolver& resolver, Persist persist);

    // `current`: with the running command's words. `base`: what the next command starts with.
    // The judge in both is main unless words name one: judge_now() picks it when it is needed.
    [[nodiscard]] Staff current() const;
    [[nodiscard]] Staff base() const;
    // What the main agent, the judge and the compactor run on: they take a change up only between
    // commands, with run_on(), so a set_models answer can say which changes have to wait.
    [[nodiscard]] Staff running() const;
    void run_on(Staff staff);
    // The models for a role, the first one first. Workers the user named rotate on each call; a
    // pick of lol's is followed by main, which takes over when it does not work.
    [[nodiscard]] std::vector<std::string> models_for(std::string_view role);
    [[nodiscard]] std::string model_for(std::string_view role);
    // The judge of the running command: never of a family that did some of the work, when the
    // profile serves another that is good enough.
    [[nodiscard]] std::string judge_now() const;
    // The compactor of the running command.
    [[nodiscard]] std::string compact_now() const;
    // The current command finished: a `command`-scoped override ends.
    void end_command();

    // `/model`: every role on `ref`, and the words said before are forgotten.
    void main_is(const std::string& ref);
    // "just X", as a later session finds it saved.
    void keep_all_on_main();
    // Words leave a role open and nobody picked for this main yet.
    [[nodiscard]] bool wants_picks() const;
    void offer(StaffPicks picks);
    [[nodiscard]] StaffPicks picks() const;
    // `ref` is in use, or offered, on lol's own account.
    [[nodiscard]] bool picked(std::string_view ref) const;
    // It does not work here: main does its job until lol exits. True the first time.
    bool bar(const std::string& ref);
    [[nodiscard]] bool barred(std::string_view ref) const;

    // Who wrote this run's changes. begin_run(): nobody yet.
    void begin_run();
    void worked(const std::string& ref);

    // One line for the user, when lol picked some of the staff; else empty.
    [[nodiscard]] std::string summary() const;
    // The staff as the main agent reads it: who does what, and what else `task {model}` may name.
    [[nodiscard]] std::string brief() const;

    // The `set_models` tool. Always offered (contracts § 5 says why).
    [[nodiscard]] LocalTool tool();

    // Applies `set_models` args; the text is the tool's answer, resolution included.
    [[nodiscard]] std::expected<std::string, std::string> apply(const boost::json::object& args);

private:
    using Roles = std::set<std::string, std::less<>>;

    struct Words {
        Staff staff;
        Roles said; // the roles the user named a model for
    };

    // Puts `refs` (one, or several for the workers) in `role`, "all" for every role.
    static void put(Words& words, std::string_view role, const std::vector<std::string>& refs);

    [[nodiscard]] bool usable(const std::string& ref) const { return !barred_.contains(ref); }

    [[nodiscard]] bool picks_hold(const Words& words) const;
    [[nodiscard]] Staff filled(const Words& words) const;
    [[nodiscard]] std::string judge_for(const Words& words) const;
    [[nodiscard]] Words in_force() const; // in the running command
    // The compactor in `words` is lol's pick, not the user's.
    [[nodiscard]] bool pick_compacts(const Words& words) const;

    const ModelResolver& resolver_;
    Persist persist_;
    mutable std::mutex mu_;
    Words base_;
    std::optional<Words> command_;
    Staff running_;
    Roles running_said_;
    StaffPicks picks_;
    std::string picked_for_; // the main model picks_ were made for
    Roles barred_;
    std::vector<std::string> worked_;
    std::size_t next_worker_ = 0;
};

} // namespace lol::agent
