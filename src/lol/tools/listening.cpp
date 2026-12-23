#include "lol/tools/listening.hpp"

#include "lol/os/process.hpp"
#include "lol/tools/process.hpp"

namespace lol::tools {

std::vector<std::string> listening_on(pid_t pgid) {
    return os::listening_on(group_members(pgid));
}

} // namespace lol::tools
