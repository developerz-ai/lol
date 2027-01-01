#pragma once

// Whether a command is a server: the TCP addresses its processes listen on.

#include <sys/types.h>

#include <string>
#include <vector>

namespace lol::tools {

// `127.0.0.1:8000`, `[::1]:5173` or `*:8080` (every interface), each once, sorted: what the
// processes of the command listen on (processes_of). Empty when none does, or the kernel does not
// say. Scans every process: for the blocking pool, where it is asked often.
[[nodiscard]] std::vector<std::string> listening_on(pid_t leader);

} // namespace lol::tools
