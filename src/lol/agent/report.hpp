#pragma once

#include "lol/provider/messages.hpp"

#include <string>
#include <string_view>
#include <vector>

// The final report of a run (prompts/system.md § Communicating): what it is made of, and the one
// text a run delivers when more was said after it.
namespace lol::agent {

// Its core is there: what changed and what proves it.
[[nodiscard]] bool is_final_report(std::string_view text);

// Sections of the final-report shape a reader has to miss when they are not there. The others are
// conditional, or say nothing when absent (Next).
[[nodiscard]] std::vector<std::string_view> missing_report_sections(std::string_view report);

// The final report, with nothing but the list ticked off beside it: the run is over.
[[nodiscard]] bool ends_with_report(const provider::Message& reply);

// A report that lacks some of them says so: "Deferred: not stated". Asking the model for them
// starts it working again on a task that is done. A plain answer stays as it is.
[[nodiscard]] std::string with_all_sections(std::string report);

// What a run delivers over several closing replies (a judge's question, mail after the report):
// the one that answered the user first, word for word, with what was said after it below. A later
// reply takes its place only when it is as whole (a report for a report, and no shorter) and still
// names every file, PR, URL and variable the earlier one named: a word about one gap never
// replaces the report about the run. An answer given again in other words is delivered once, as
// the later one has it; a reply in which every word stood before adds nothing.
class Report {
public:
    static constexpr std::string_view kSince = "\n\nSince then:\n";

    // The agent ended its turn with `said`.
    void add(std::string said);

    // The reply so far answered the goal, whatever its form (the judge read it): it stands from
    // here on, as a final report does by itself.
    void stands() { stands_ = !text_.empty(); }

    // The model was asked for one report in the place of all of it. Only a report takes that place,
    // and what it no longer names is said below it.
    void rewrite(std::string said);

    [[nodiscard]] const std::string& text() const { return text_; }

    // Something the user is owed: a final report, or what stands(). Else text() is the last reply
    // and the next takes its place ("I wait for the build").
    [[nodiscard]] bool kept() const { return whole_ || stands_; }

private:
    std::string text_;
    std::string last_;   // the reply added last: the same one again adds nothing
    bool whole_ = false; // text_ holds a final report
    bool stands_ = false;
};

// What a run reported before it stopped in the middle of a later turn (the provider failed in the
// round after the report): its closing replies since `goal` was asked, when one of them is kept().
// Nothing when the last turn of `history` had ended: what comes next is another run.
[[nodiscard]] Report report_before_stop(const provider::Messages& history, std::string_view goal);

} // namespace lol::agent
