#pragma once

#include <expected>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::agent {

// Who may write which paths while a hive runs: the file set is the lock (docs/idea/05). Paths
// nobody claimed belong to the coordinator, `main`.
class Ownership {
public:
    explicit Ownership(std::filesystem::path root) : root_(std::move(root)) {}

    // Claims `globs` for `agent`. Fails, naming the holder, when a glob overlaps a live claim.
    [[nodiscard]] std::expected<void, std::string> claim(std::string agent,
                                                         std::vector<std::string> globs);
    void release(std::string_view agent);

    // The agent holding `path` (absolute or relative to the root); nullopt = unclaimed.
    [[nodiscard]] std::optional<std::string> owner_of(const std::filesystem::path& path) const;

    // May `agent` write `path`? main may write anything unclaimed; a subagent only inside its
    // own claim (none = nowhere). Claims match anchored at the root, as they overlap-check.
    // The error is the tool result: `<path> is owned by <agent>, report the collision instead`.
    [[nodiscard]] std::expected<void, std::string>
    check_write(std::string_view agent, const std::filesystem::path& path) const;

    // `name: globs` for each live claim except `except`, for a brief's roster line.
    [[nodiscard]] std::string roster(std::string_view except) const;

    // Repo-relative, `/`-separated.
    [[nodiscard]] std::string relative(const std::filesystem::path& path) const;

    [[nodiscard]] const std::filesystem::path& root() const { return root_; }

private:
    // A claim's literal directory part, resolved through symlinked directories like relative().
    [[nodiscard]] std::string resolve_claim(std::string_view glob) const;
    std::filesystem::path root_;
    mutable std::mutex mu_;
    std::map<std::string, std::vector<std::string>, std::less<>> claims_;
};

} // namespace lol::agent
