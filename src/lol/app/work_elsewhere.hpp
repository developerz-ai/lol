#pragma once

#include <filesystem>
#include <string>

namespace lol::app {

class Session;

// For the end of a report: where the work is when it is not where the user stands (`here`), as
// after `lol -w tags`, whose files the repo it was started in does not have, or when an agent
// opened a worktree by itself. Empty when it is there, when nothing is left outside the base, or
// when a PR has all of it. Asks git: never on an I/O thread.
[[nodiscard]] std::string work_elsewhere(Session& session, const std::filesystem::path& here);

} // namespace lol::app
