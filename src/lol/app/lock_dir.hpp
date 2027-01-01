#pragma once

#include "lol/tools/fs.hpp"

#include <filesystem>

namespace lol::app {

// Waits for, then holds, the flock of `dir` until destroyed: one lol after the other makes, moves
// or saves what is in it. For a moment only, never while a question waits. The directory itself is
// locked, so no lock file is left behind. Where that cannot be (NFS), it is no reason to refuse: it
// goes on without the lock, and logs it. Empty when there is no such directory.
[[nodiscard]] tools::UniqueFd lock_dir(const std::filesystem::path& dir);

} // namespace lol::app
