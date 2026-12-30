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

// A report that lacks some of them says so: "Deferred: not stated". Asking the model for them
// starts it working again on a task that is done. A plain answer stays as it is.
[[nodiscard]] std::string with_all_sections(std::string report);

// Something that a report told the user, and that a later one must not lose.
struct Owed {
    enum class Kind { deferred, warned, variable };

    Kind kind = Kind::deferred;
    std::string what{};
};

// What a run delivers over several closing replies (a judge's gap, mail after the report): one
// text, the last state first.
// - A report that is as whole as one before takes its place, with everything said since: the judge
//   reads it, so what the user gets is what was accepted. What that one deferred or warned of, and
//   the new one does not speak of, is told below by lol (owed()): it is never lost.
// - One about a part goes above the others, as what it says is newer, and takes the place of an
//   earlier one about that part alone.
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
    void stands() { stands_ = !said_.empty(); }

    // What the agent said: this is what the judge reads.
    [[nodiscard]] const std::string& said() const { return said_; }

    // lol's word to the user, below said(): what an earlier report deferred or warned of, and the
    // variables it named, that nothing said since speaks of. It claims nothing, so nobody judges
    // it, and the agent, who did not write it, is not asked to take it out. Empty: nothing.
    [[nodiscard]] std::string owed() const;

    // What the user reads: both. add() of another Report knows the second part again: a turn has
    // one of its own, whose text the run goes on with.
    [[nodiscard]] std::string text() const { return said_ + owed(); }

    // Something the user is owed: a final report, or what stands(). Else said() is the last reply
    // and the next takes its place ("I wait for the build").
    [[nodiscard]] bool kept() const { return whole_ || stands_; }

private:
    struct Part {
        std::string said;    // a report, or an answer
        std::string since{}; // and what was added to it
    };

    // The lines of owed() at the end of `said`, out of it and into owed_.
    void take_owed(std::string& said);

    std::vector<Part> parts_; // the newest first
    std::vector<Owed> owed_;
    std::string said_;   // all of parts_
    std::string last_;   // what was said last
    bool whole_ = false; // one of them is a final report
    bool stands_ = false;
};

// How lol begins the turn that goes on with a run in a new lol, which names the goal once more
// (app/unfinished.cpp).
inline constexpr std::string_view kResumed = "lol was closed before this run was done.";
// The open gap of a run whose judge only a person can bring back. The turn that goes on holds it,
// too.
inline constexpr std::string_view kNoJudge =
    "No judge could be reached to weigh your last report: it stands, and only the proof is owed.";

// What a run that stopped and goes on has reported: its closing replies since `goal` was first
// asked, when one of them is kept(). So is one that was delivered for want of a judge, whatever its
// form; `delivered`: the last one was.
[[nodiscard]] Report report_before_stop(const provider::Messages& history,
                                        std::string_view goal,
                                        bool delivered = false);

} // namespace lol::agent
