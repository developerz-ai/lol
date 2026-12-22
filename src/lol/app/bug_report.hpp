#pragma once

#include "lol/app/command.hpp"
#include "lol/config/scrub.hpp"
#include "lol/store/sessions.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// `/bug` and `lol bug` (docs/idea/01-cli.md § Bug reports): a file the user looks through and
// attaches to a public issue. lol sends nothing.
namespace lol::app {

struct BugInput {
    std::string text;          // what went wrong, in the user's words; may be empty
    std::filesystem::path cwd; // whose sessions to look at; empty when it cannot be read
    CommandOwner owner{};      // of the git and gh that are asked for their version
    // What a running lol knows and lol.db does not.
    std::optional<std::int64_t> session{};                     // the one open here
    std::vector<std::pair<std::string, std::string>> models{}; // role → ref
    const config::Scrubber* scrubber = nullptr;                // null: from the configuration
    bool narrow = false; // a screen that breaks long lines: show a link that fits one row
};

struct BugReport {
    std::string markdown;
    std::string link; // to a new issue, with a title and a short body
};

// `home`, and any `/home/<name>` or `/Users/<name>`, as `~` wherever it is in `text`: the name is
// the user's, and what this goes into is public.
[[nodiscard]] std::string without_homes(std::string text, std::string_view home);

// Never fails: what cannot be read is said in the report.
[[nodiscard]] BugReport make_bug_report(const BugInput& input);

// Makes the report and writes it to ~/.lol/reports/. What to tell the user, line by line: where it
// is and what to do with it, or the report itself when it cannot be written.
[[nodiscard]] std::vector<std::string> file_bug_report(const BugInput& input);

// The session's last run has no end in lol.db and no lol has the session open: that lol crashed or
// was killed.
[[nodiscard]] bool stopped_unexpectedly(const store::Session& session,
                                        const std::filesystem::path& locks_dir);

} // namespace lol::app
