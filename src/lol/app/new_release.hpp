#pragma once

#include "lol/app/error.hpp"
#include "lol/store/error.hpp"
#include "lol/update/self_update.hpp"

#include <filesystem>
#include <functional>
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

// The lol that stands at the running one's path by now, when it is newer: it was updated since, by
// itself or by hand.
struct NewerLol {
    std::string version;
    std::string command; // what starts it: `lol`, or its path where `lol` on PATH is not this file
};

[[nodiscard]] std::optional<NewerLol> newer_in_place(const std::filesystem::path& exe,
                                                     std::string_view current);

// What to do with a newer lol, given the command that starts it.
using WayOn = std::function<std::string(std::string_view lol)>;

// Why lol.db did not open, for the user. One that a newer lol has migrated needs no `lol update`
// where that lol is in this one's place already: the fix is then `way_on`, by default to run the
// same command again.
[[nodiscard]] Error db_error(store::Error error, const WayOn& way_on = {});

} // namespace lol::app
