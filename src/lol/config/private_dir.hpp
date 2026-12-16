#pragma once

#include <filesystem>
#include <system_error>

namespace lol::config {

// Creates `dir` and its missing parents, each 0700 from the start (whatever the umask); one that
// exists is left as it is. Everything that makes ~/.lol, or a directory in it, goes through here:
// it holds keys, transcripts and file contents.
[[nodiscard]] std::error_code create_private_dir(const std::filesystem::path& dir);

// Closes an existing `dir` (or the one a symlink names) to group and others: 0700. Fine when it is
// closed already or not there; operation_not_permitted when it is open and another user's.
[[nodiscard]] std::error_code close_to_others(const std::filesystem::path& dir);

} // namespace lol::config
