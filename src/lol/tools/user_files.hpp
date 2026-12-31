#pragma once

// What bash asks git about the files the user had not committed, right before a command that may
// lose them (09 § The user's uncommitted work): which of them are committed by now, and a commit
// that keeps what they had staged.

#include "lol/guards/user_work.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <memory>
#include <string>
#include <vector>

namespace lol::tools {

struct Ctx;

// `work` without the files that are committed since: each is at HEAD byte for byte as it lies
// there, nothing else of it is staged, and so no command can lose it; or it was deleted, and HEAD
// has it no more either. `work` itself when none is. Whatever is no plain file (a directory
// recorded as a whole, a link, a submodule), and one whose bytes a filter changes on their way into
// git, stays. An error: git could not say, and every one of them counts as before.
[[nodiscard]] boost::asio::awaitable<
    std::expected<std::shared_ptr<const guards::UserWork>, std::string>>
still_uncommitted(const Ctx& ctx,
                  std::shared_ptr<const guards::UserWork> work,
                  std::vector<std::string> env);

// The tracked files' staged and unstaged state as one commit (`git stash create`: the stash stack
// is not touched), under a ref of lol's own so no gc takes it. kept/ holds the working files only:
// a staged version that differs from its working file would be lost to a reset. Empty: nothing
// tracked differs from HEAD (on an unborn branch: nothing staged), or no git here.
[[nodiscard]] boost::asio::awaitable<std::expected<std::string, std::string>>
keep_index(const Ctx& ctx, const std::filesystem::path& root, std::vector<std::string> env);

} // namespace lol::tools
