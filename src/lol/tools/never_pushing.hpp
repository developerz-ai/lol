#pragma once

#include <string>
#include <vector>

namespace lol::tools {

// `env` (of child_environment) for a command whose commits have to stay on this machine: an entrant
// of a race (docs/idea/05 § Races). `git push` fails there, out of a script and in every repository
// too, and `gh` has no login, so it opens and merges nothing. Fetching works as before. What is not
// covered: a script that pushes to a remote with a `pushurl` of its own; the bash tool stops such
// a push when it stands on the line itself (GitStop).
[[nodiscard]] std::vector<std::string> never_pushing(std::vector<std::string> env);

} // namespace lol::tools
