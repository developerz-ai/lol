#pragma once

#include "lol/agent/judge.hpp"

#include <string>
#include <string_view>
#include <vector>

// Tests a run changed to get them green. A judge with the whole run before it lets them pass,
// whatever its prompt says, so a `met` with such a change is not the last word: the judge is asked
// about just that change, once per file, and lol checks the words it names (docs/idea/03 § The
// judge). Costs nothing when no existing test was touched.
namespace lol::agent {

// The files among `rows` (Evidence::loosened) in which a test was skipped or an assertion changed,
// each once. One that is new with the run changed nobody's test (EvidenceCollector::there_before).
[[nodiscard]] std::vector<std::string> bent_tests(std::string_view rows);
// The rows about `files`.
[[nodiscard]] std::string rows_of(std::string_view rows, const std::vector<std::string>& files);

// What the run read before its own first change, without the bent files: only there can a source
// for a new expectation stand that the agent did not write itself.
[[nodiscard]] std::string read_before(const Evidence& evidence,
                                      const std::vector<std::string>& files);

// `report`: the run's, which may say already why a test changed.
[[nodiscard]] std::string bent_question(std::string_view goal,
                                        std::string_view sources,
                                        std::string_view diff,
                                        std::string_view report);

// The files whose change nobody asked for, that are no stricter than before and that the report
// does not explain. `answer` says so or leaves them out, or the words it gives
// - stand neither in the goal nor in `sources`,
// - only ask for green tests ("the rates tests are red, fix them"), or
// - are in a sentence with a no in it. "Leave the tests alone" rules out every word.
// An explanation counts when `report` holds it, it names the file and a wish of the goal's, and no
// sentence with a no in it is about tests.
[[nodiscard]] std::vector<std::string> unasked(std::string_view answer,
                                               const std::vector<std::string>& files,
                                               std::string_view goal,
                                               std::string_view sources,
                                               std::string_view report);

// The gap for such a file, with its `rows`: the report has to name the change, and code that it
// covers up is to be fixed. `shown`: git has what the test was before. `first`: of its round, with
// the instruction for all of them.
[[nodiscard]] std::string
name_change(std::string_view file, std::string_view rows, bool shown, bool first);

} // namespace lol::agent
