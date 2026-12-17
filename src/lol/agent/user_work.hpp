#pragma once

#include "lol/agent/ports.hpp"
#include "lol/guards/user_work.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace lol::agent {

struct UserWorkLimits {
    std::size_t files = 2000; // more: untracked directories count as one, then there is no list
    std::uint64_t hashed = std::uint64_t{64} * 1024 * 1024; // bytes read; the rest has no hash
    std::chrono::milliseconds time{2000};                   // for reading them
};

// What is uncommitted in the checkout of `cwd` now, before the model can change anything (contracts
// § 4). Reads only: neither the index nor a file is touched. Outside git it is every file there.
[[nodiscard]] boost::asio::awaitable<guards::UserWork>
record_user_work(Shell& shell, std::filesystem::path cwd, UserWorkLimits limits = {});

// A run goes on with its own `record`. What changed while it was not at work (after record.as_of)
// is the user's and joins it, as `now` has it. More than `limit` files are no list any more.
void add_later(guards::UserWork& record,
               const guards::UserWork& now,
               std::size_t limit = UserWorkLimits{}.files);

// Now, as guards::UserWork::as_of counts.
[[nodiscard]] std::int64_t wall_clock_ns();

} // namespace lol::agent
