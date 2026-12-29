#pragma once

// Commands that would lose what the user had not committed (09 § The user's uncommitted work).
// Internal to src/lol/guards.

#include "lol/guards/guards.hpp"
#include "lol/guards/shell.hpp"

#include <cstddef>
#include <string_view>

namespace lol::guards {

// Refused when `command` would lose the user's work and their words do not ask for it; else what
// must be copied first (Allow::keep). `parsed`: of places_named(command, false).
[[nodiscard]] Verdict keeps_user_work(std::string_view command,
                                      const Parsed& parsed,
                                      const Where& where,
                                      const UserWork& work,
                                      std::size_t* looks = nullptr); // what the reading took

} // namespace lol::guards
