#pragma once

#include "lol/app/error.hpp"
#include "lol/store/error.hpp"
#include "lol/update/self_update.hpp"

#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

namespace lol::app {

// The dim line the REPL shows about a newer release; nullopt: there is none, or `stop` came first.
// One that lol may install by itself (update::installs_itself) is put in the place of `exe` before
// that, by `<exe> update` in a process of its own: the same path as typed, and none of the download
// in the REPL's memory. It is tried once a day; when it fails, the line is that of old and the log
// says why. Blocks until then; `stop` ends the update under way, removes its half file and counts
// as no try.
[[nodiscard]] std::optional<std::string> new_release_line(const update::PassiveOptions& check,
                                                          const std::filesystem::path& exe,
                                                          update::Kv& kv,
                                                          update::Http& http,
                                                          const std::stop_token& stop);

// The version of the lol at `exe` when it is newer than `current`, the running one: it was updated,
// by itself or by hand, since this one started.
[[nodiscard]] std::optional<std::string> newer_in_place(const std::filesystem::path& exe,
                                                        std::string_view current);

// Why lol.db did not open, for the user. One that a newer lol has migrated needs no `lol update`
// where that lol is in this one's place already: the fix is then `again`, for the one there now.
[[nodiscard]] Error db_error(store::Error error, std::string_view again = "run it again");

} // namespace lol::app
