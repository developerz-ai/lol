#include "lol/agent/claims.hpp"

#include "lol/agent/files.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <utility>

namespace lol::agent {

namespace {

// The `Ran:` entries of a report: `<command> → <result>`, one per line or `;`-separated.
std::vector<std::pair<std::string, std::string>> ran_claims(std::string_view report) {
    std::vector<std::pair<std::string, std::string>> out;
    bool in_ran = false;
    for (auto rest = report; !rest.empty();) {
        auto line = trim_chars(next_piece(rest, '\n'), " \t\r");
        if (line.starts_with("Ran:")) {
            in_ran = true;
            line.remove_prefix(4);
        } else if (in_ran) {
            // The report's next field: `Assumed:`, `Not done:`, `Collisions:`.
            const auto colon = line.find(':');
            const bool field = colon != std::string_view::npos && colon > 0 && colon < 12 &&
                               std::isupper(static_cast<unsigned char>(line.front())) != 0;
            if (line.empty() || line.starts_with("```") || field) {
                in_ran = false;
                continue;
            }
        } else {
            continue;
        }
        for (auto items = line; !items.empty();) {
            auto item = next_piece(items, ';');
            auto arrow = item.find("→");
            auto width = std::string_view{"→"}.size();
            if (arrow == std::string_view::npos) {
                arrow = item.find("->");
                width = 2;
            }
            if (arrow == std::string_view::npos) {
                continue;
            }
            auto cmd = trim_chars(item.substr(0, arrow), " \t`-*");
            std::string result;
            for (const char c : item.substr(arrow + width)) {
                result += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            if (!cmd.empty()) {
                out.emplace_back(std::string(cmd), std::move(result));
            }
        }
    }
    return out;
}

// Does a `Ran:` result say the command passed? Failures that are counted as none say so (`0
// failed`, `0 tests failed out of 42`, `Errors: 0`); any other mention of a failure or an error
// does not.
bool claims_pass(std::string_view result) {
    bool zero_failures = false;
    for (auto rest = result; !rest.empty();) {
        const auto clause = rest.substr(0, rest.find_first_of(",;.()"));
        rest.remove_prefix(std::min(clause.size() + 1, rest.size()));
        std::vector<std::string> words;
        bool inside = false;
        for (const char c : clause) {
            const bool letter = std::isalnum(static_cast<unsigned char>(c)) != 0;
            if (letter && !inside) {
                words.emplace_back();
            }
            if (letter) {
                words.back() += c;
            }
            inside = letter;
        }
        for (std::size_t i = 0; i < words.size(); ++i) {
            if (!words[i].contains("fail") && !words[i].contains("error")) {
                continue;
            }
            auto count = i;
            while (count > 0 && (count == i || words[count].starts_with("test") ||
                                 words[count].starts_with("case"))) {
                --count;
            }
            if (words[count] != "0" && words[count] != "no" &&
                (i + 1 == words.size() || words[i + 1] != "0")) {
                return false;
            }
            zero_failures = true;
        }
    }
    return zero_failures || std::ranges::any_of(
                                std::array<std::string_view, 6>{
                                    "pass", "ok", "exit 0", "exit=0", "green", "succeed"},
                                [&](std::string_view w) { return result.contains(w); });
}

// The words of a plain command (no quotes, see ran_exactly), without the wrappers that do not
// change what it runs (`heavy`, `time`, `nice`, `env`). An assignment stays: it can
// (`PYTEST_ADDOPTS=--collect-only pytest` runs no test).
std::vector<std::string_view> command_words(std::string_view command) {
    std::vector<std::string_view> words;
    for (auto rest = command; !rest.empty();) {
        if (auto word = next_piece(rest, ' '); !word.empty()) {
            words.push_back(word);
        }
    }
    for (auto at = words.begin(); at != words.end();) {
        if (*at == "heavy" || *at == "time" || *at == "nice" || *at == "env" || *at == "command" ||
            *at == "exec") {
            at = words.erase(at);
        } else if (at->contains('=') && !at->starts_with('-')) {
            ++at;
        } else {
            break;
        }
    }
    return words;
}

// Is a bash call's recorded line, and so its exit, the claimed command's own? The shell is not
// parsed: only a plain line counts, the claimed command word for word, optionally after `cd <dir>
// &&` steps and wrappers (heavy, env), optionally ending in `2>&1`. A quote, `#`, `;`, `|`, `<`,
// `>`, a lone `&`, `$` or a backtick anywhere makes it no evidence: the worker can run the
// command plainly.
bool ran_exactly(std::string_view recorded, std::string_view claimed) {
    const auto want = command_words(claimed);
    auto line = trim_chars(recorded, " \t");
    if (constexpr std::string_view kMerged = " 2>&1"; line.ends_with(kMerged)) {
        line = trim_chars(line.substr(0, line.size() - kMerged.size()), " \t");
    }
    if (want.empty() || line.find_first_of("'\"`#;|<>$\\\n\r") != std::string_view::npos) {
        return false;
    }
    std::vector<std::string_view> steps;
    for (auto rest = line;;) {
        const auto at = rest.find('&');
        if (at == std::string_view::npos) {
            steps.push_back(rest);
            break;
        }
        if (rest.substr(at, 2) != "&&") {
            return false; // a background `&`: its exit is not waited for
        }
        steps.push_back(rest.substr(0, at));
        rest.remove_prefix(at + 2);
    }
    for (std::size_t i = 0; i + 1 < steps.size(); ++i) {
        const auto words = command_words(steps[i]);
        if (words.size() != 2 || words[0] != "cd") {
            return false; // only `cd <dir>` may come first
        }
    }
    return std::ranges::equal(command_words(steps.back()), want);
}

} // namespace

std::string_view status_line(std::string_view report) {
    while (!report.empty()) {
        if (auto line = trim_chars(next_piece(report, '\n'), " \t\r");
            line.starts_with("Status:")) {
            return line;
        }
    }
    return {};
}

std::string_view outcome(std::string_view report) {
    auto line = status_line(report);
    line.remove_prefix(std::min(line.size(), std::string_view{"Status:"}.size()));
    line = trim_chars(line, " \t*`");
    return line.substr(0, line.find_first_not_of("abcdefghijklmnopqrstuvwxyz"));
}

std::vector<std::string> unbacked_claims(std::string_view report,
                                         std::string_view agent,
                                         std::span<const CommandRecord> records) {
    std::vector<std::string> unbacked;
    for (const auto& [cmd, result] : ran_claims(report)) {
        if (!claims_pass(result)) {
            continue;
        }
        // Its last run decides: a pass before a failure backs nothing.
        const auto last = std::ranges::find_last_if(records, [&](const CommandRecord& r) {
            return r.agent == agent && r.tool == "bash" && ran_exactly(r.command, cmd);
        });
        if (last.empty() || last.front().exit_code != 0) {
            unbacked.push_back(std::format("`{}`", cmd));
        }
    }
    return unbacked;
}

std::optional<ReportMail> report_mail(std::string_view text) {
    const bool finished = text.starts_with("finished (");
    const auto head = next_piece(text, '\n');
    if ((!finished && !head.starts_with("stopped early (")) || !text.starts_with("agent ")) {
        return std::nullopt;
    }
    constexpr std::string_view kDot = " · ";
    const auto line = next_piece(text, '\n'); // `agent <name> · <n> tok · <time>`
    const auto dot = line.find(kDot);
    ReportMail out{.finished = finished,
                   .cost = dot == std::string_view::npos ? std::string_view{}
                                                         : line.substr(dot + kDot.size()),
                   .gist = {}};
    while (out.gist.empty() && !text.empty()) {
        const auto said = trim_chars(next_piece(text, '\n'), " \t\r");
        if (!(outcome(said) == "done" && said.ends_with("done")) && !said.starts_with("```")) {
            out.gist = said;
        }
    }
    return out;
}

} // namespace lol::agent
