#pragma once

#include "lol/agent/judge.hpp"
#include "lol/provider/messages.hpp"

#include <span>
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

// What a run delivers over several closing replies (a judge's gap, mail after the report): one
// text, the last state first.
// - A report that is as whole as the one before takes its place, with everything said since: the
//   judge reads it, so what the user gets is what was accepted.
// - One about a part goes above it, as what it says is newer.
// - A word about one gap, or a report of a round that changed nothing, goes below it.
// - An answer given again in other words is delivered once, as the later one has it, and a reply
//   that stands word for word in what was said last adds nothing.
class Report {
public:
    static constexpr std::string_view kSince = "\n\nSince then:\n";
    static constexpr std::string_view kBefore = "\n\nReported before that:\n";

    // The agent ended its turn with `said`.
    void add(std::string said);

    // The reply so far answered the goal, whatever its form (the judge read it): it stands from
    // here on, as a final report does by itself.
    void stands() { stands_ = !text_.empty(); }

    // What the judge found wrong in the words of text(), put right where it stands.
    void correct(std::span<const Correction> corrections);

    [[nodiscard]] const std::string& text() const { return text_; }

    // Something the user is owed: a final report, or what stands(). Else text() is the last reply
    // and the next takes its place ("I wait for the build").
    [[nodiscard]] bool kept() const { return whole_ || stands_; }

private:
    std::string text_;     // all of it
    std::string standing_; // the report, or the answer, it opens with
    std::string last_;     // what was said last
    bool whole_ = false;   // standing_ is a final report
    bool stands_ = false;
};

// What a run reported before it stopped in the middle of a later turn (the provider failed in the
// round after the report): its closing replies since `goal` was asked, when one of them is kept().
// Nothing when the last turn of `history` had ended: what comes next is another run.
[[nodiscard]] Report report_before_stop(const provider::Messages& history, std::string_view goal);

} // namespace lol::agent
