#include "lol/tools/listening.hpp"

#include "lol/os/process.hpp"
#include "lol/tools/process.hpp"

namespace lol::tools {

std::vector<std::string> listening_on(pid_t leader) {
    return os::listening_on(processes_of(leader));
}

} // namespace lol::tools
