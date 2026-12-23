#pragma once

#include "lol/app/command.hpp"

#include <chrono>
#include <expected>
#include <filesystem>
#include <set>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What the files of a checkout hold at one moment, so that a check can be told to be of the files
// as they are now, whoever changed them and however (09 § What a check proves).
namespace lol::app {

// The files git tracks and those it does not ignore, by content: the id of the tree git makes of
// them. A commit, an amend or a rebase that leaves them alone leaves it alone.
struct TreePrint {
    std::filesystem::path top{}; // the checkout
    std::string tree{};

    bool operator==(const TreePrint&) const = default;
};

using Files = std::set<std::string, std::less<>>; // from the checkout's root

// An error says why nobody can tell, in words for the user.
template <class T>
using Told = std::expected<T, std::string>;

// How long a look may take, all of its git calls together.
inline constexpr std::chrono::seconds kLookBound{5};

struct Patience {
    std::chrono::steady_clock::time_point until;
    std::stop_token stop{};
};

// Blocking: for the pool, or a thread of the session's own.
class TreeReader {
public:
    TreeReader() = default;
    TreeReader(const TreeReader&) = delete;
    TreeReader& operator=(const TreeReader&) = delete;
    TreeReader(TreeReader&&) = delete;
    TreeReader& operator=(TreeReader&&) = delete;
    virtual ~TreeReader() = default;

    // The checkout `dir` is in, or will be once a command has made it.
    [[nodiscard]] virtual Told<TreePrint> read(const std::filesystem::path& dir,
                                               const Patience& patience) = 0;
    // The files that do not hold the same in both.
    [[nodiscard]] virtual Told<Files>
    changed(const TreePrint& from, const TreePrint& to, const Patience& patience) = 0;
    // Those of `files` that HEAD has; of very many only the first ones are asked about.
    [[nodiscard]] virtual Files
    committed(const std::filesystem::path& top, const Files& files, const Patience& patience) = 0;
};

// Git does it, on a copy of the index: no lock is taken and nothing written in the repository. What
// is new goes as objects into `store` (0700, its owner's to remove), which only this one reads.
class GitTrees final : public TreeReader {
public:
    explicit GitTrees(std::filesystem::path store, CommandOwner owner = {})
        : store_(std::move(store)), owner_(std::move(owner)) {}

    [[nodiscard]] Told<TreePrint> read(const std::filesystem::path& dir,
                                       const Patience& patience) override;
    [[nodiscard]] Told<Files>
    changed(const TreePrint& from, const TreePrint& to, const Patience& patience) override;
    [[nodiscard]] Files committed(const std::filesystem::path& top,
                                  const Files& files,
                                  const Patience& patience) override;

private:
    // `script`, with `args` as its `$1` and on; the store is `$0`.
    [[nodiscard]] Told<std::string> run(std::string_view script,
                                        std::vector<std::string> args,
                                        const std::filesystem::path& dir,
                                        const Patience& patience) const;

    std::filesystem::path store_;
    CommandOwner owner_;
};

} // namespace lol::app
