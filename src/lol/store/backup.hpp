#pragma once

#include "lol/store/error.hpp"

#include <chrono>
#include <filesystem>

namespace lol::store {

// A copy of the SQLite database `from`, whoever has it open: `to` is one file that holds what was
// committed when the copy began, the `-wal` included. `from` is only read, and no file is left
// beside it. Waits at most `wait` for a writer. `to` is there whole or not at all; its directory
// has to exist.
[[nodiscard]] Result<void> back_up(const std::filesystem::path& from,
                                   const std::filesystem::path& to,
                                   std::chrono::milliseconds wait);

} // namespace lol::store
