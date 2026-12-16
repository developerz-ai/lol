#pragma once

#include "lol/agent/toolset.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <mutex>
#include <optional>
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

    // `opus + glm`: the status line's staff summary.
    [[nodiscard]] std::string line() const;

    friend bool operator==(const Staff&, const Staff&) = default;
};

// A catalog row as the staffing rule needs it (slice 05's catalog fills these).
struct CatalogModel {
    std::string id;
    std::string family;             // "claude", "glm", "kimi", …
    std::string profile;            // staffing never crosses profiles
    std::optional<double> price_in; // per million input tokens; nullopt = unknown
    bool tool_calling = true;
    std::int64_t context = 128'000;
};

// `main` = the pick; `worker` = main; `explore`/`compact` = the cheapest tool-calling model with
// ≥ 128k context in the same profile; `judge` = the priciest (most capable) model of another
// family, else main. No catalog → every role uses main.
[[nodiscard]] Staff auto_staff(const CatalogModel& main, std::span<const CatalogModel> catalog);

// Resolves a plain-words ref ("glm 5.4", "kimi k3 from moonshot") against the catalog; slice
// 03's fuzzy refs implement it.
class ModelResolver {
public:
    virtual ~ModelResolver() = default;
    [[nodiscard]] virtual std::expected<std::string, std::string>
    resolve(std::string_view ref) const = 0;
    // Does this message name a model or provider? Gates the set_models tool.
    [[nodiscard]] virtual bool mentions_model(std::string_view text) const = 0;
};

// The live staff: the default plus an optional override for the current command. Read by
// every agent's strand, written by set_models.
class StaffBoard {
public:
    using Persist = std::function<std::expected<void, std::string>(const Staff&)>;

    StaffBoard(Staff base, const ModelResolver& resolver, Persist persist);

    [[nodiscard]] Staff current() const;
    // The staff the next command starts with: no command override.
    [[nodiscard]] Staff base() const;
    // A command starts. Its main agent, judge and compactor run on `running` until it ends, so
    // a set_models answer can say which changes have to wait.
    void begin_command(Staff running);
    // The model list for a role. Workers rotate through `worker` on each call.
    [[nodiscard]] std::vector<std::string> models_for(std::string_view role);
    // The current command finished: a `command`-scoped override ends.
    void end_command();

    // The `set_models` tool; offered only when the message mentions a model.
    [[nodiscard]] LocalTool tool();

    // Applies `set_models` args; the text is the tool's answer, resolution included.
    [[nodiscard]] std::expected<std::string, std::string> apply(const boost::json::object& args);

private:
    const ModelResolver& resolver_;
    Persist persist_;
    mutable std::mutex mu_;
    Staff base_;
    std::optional<Staff> command_;
    Staff running_;
    std::size_t next_worker_ = 0;
};

} // namespace lol::agent
