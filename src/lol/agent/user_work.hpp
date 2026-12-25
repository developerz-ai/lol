#pragma once

#include "lol/agent/ports.hpp"
#include "lol/guards/user_work.hpp"

#include <boost/asio/awaitable.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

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

// The record for the next line of a conversation, from the last one's: what lol changed in it stays
// lol's to undo. add_later(), and what is no longer uncommitted leaves the list: nothing of it can
// be lost. `now` itself when the last record is no list, or of another checkout.
[[nodiscard]] guards::UserWork carried(guards::UserWork record, guards::UserWork now);

// The files lol's own stdout and stderr go to (`lol -p … > out.txt 2> err.txt` in a checkout).
// They grow as lol prints: neither the user's work nor the run's, and never a new fact.
class OwnOutput {
public:
    OwnOutput();

    [[nodiscard]] bool holds(const std::filesystem::path& file) const;

private:
    struct Id {
        std::uint64_t device = 0;
        std::uint64_t inode = 0;
        bool operator==(const Id&) const = default;
    };

    std::vector<Id> files_{}; // of those that are regular files
};

// Now, as guards::UserWork::as_of counts.
[[nodiscard]] std::int64_t wall_clock_ns();

} // namespace lol::agent
