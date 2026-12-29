#pragma once

#include "lol/agent/command_log.hpp"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// What an agent's final report says of itself (prompts/subagent.md), held against what lol saw.
namespace lol::agent {

// Its `Status:` line, trimmed; empty without one.
[[nodiscard]] std::string_view status_line(std::string_view report);
// The word it begins with: `done`, `partial`, `blocked`; empty without one.
[[nodiscard]] std::string_view outcome(std::string_view report);

// The commands it says passed (`Ran: <command> → <result>`) whose last bash call by `agent` in
// `records` did not exit 0, or that it never ran: each quoted in backticks. Only a plain line is
// evidence: the claimed command word for word, its assignments too, after `cd <dir> &&` steps and
// wrappers at most.
[[nodiscard]] std::vector<std::string> unbacked_claims(std::string_view report,
                                                       std::string_view agent,
                                                       std::span<const CommandRecord> records);

// A background agent's report as its mail carries it (Hive::run_background), taken apart for a
// screen. Views into `text`.
struct ReportMail {
    bool finished = false; // else it stopped early
    std::string_view cost; // `23608 tok · 6s`
    std::string_view gist; // its first line that says more than `Status: done`; may be empty
};

// nullopt: a message, no report.
[[nodiscard]] std::optional<ReportMail> report_mail(std::string_view text);

} // namespace lol::agent
