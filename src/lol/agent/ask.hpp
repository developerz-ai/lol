#pragma once

#include "lol/agent/toolset.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

// `ask` (contracts § 3, 10-ui § Up-front picks, decisions 017 and 027): main's one way to ask the
// user, in as many rounds as it takes: in a run before its first change, in a plain line at any
// time. With nobody at the keyboard it ends the run.
namespace lol::agent {

struct Question {
    std::string text;
    std::vector<std::string> options; // 2 to 4, the recommended one first
    std::string why;

    bool operator==(const Question&) const = default;
};

struct Decision {
    std::string question;
    std::string answer;
    bool by_user = false; // false: the default, because nobody answered

    bool operator==(const Decision&) const = default;
};

// `Pricing page style: match the docs site (default)`
[[nodiscard]] std::string decision_line(const Decision& decision);

// The questions as a reader without the screen gets them: numbered, the options (the recommended
// one marked) and why, one block each.
[[nodiscard]] std::string questions_text(const std::vector<Question>& questions);

// Where the user is. Cancelling `ask` (Esc) takes the questions off the screen.
class Asker {
public:
    Asker() = default;
    Asker(const Asker&) = delete;
    Asker& operator=(const Asker&) = delete;
    Asker(Asker&&) = delete;
    Asker& operator=(Asker&&) = delete;
    virtual ~Asker() = default;

    // One decision per question, in order. `waits`: for as long as the user takes; else it ends by
    // itself with the first options when nobody answers.
    virtual boost::asio::awaitable<std::vector<Decision>> ask(std::vector<Question> questions,
                                                              bool waits) = 0;
    // What the run goes by, answered or not, for its report.
    virtual void decided(const std::vector<Decision>& decisions) = 0;
};

// Who answers `ask` in this run.
enum class AskMode : std::uint8_t {
    screen,   // a run with the user at the keyboard: on the screen, until main's first change
    any_time, // a message: on the screen, whatever main did before, until the user answers
    stop,     // nobody is there (-p, --json, a woken run): the questions end the run, always
};

// The state of `ask` in one run. Any thread.
class Asking {
public:
    // `asker`: the screen; unused by `stop`. `earlier`: the picks this run had before it stopped.
    // `work_begun`: main's first change came, so a run's start phase is over. `scrub` takes keys
    // out of questions and answers. `heard` gets each answer that is the user's own, the earlier
    // ones too.
    Asking(Asker* asker,
           AskMode mode,
           std::vector<Decision> earlier,
           std::function<bool()> work_begun,
           std::function<std::string(std::string_view)> scrub,
           std::function<void(std::string_view)> heard = {});

    [[nodiscard]] LocalTool tool();

    [[nodiscard]] std::vector<Decision> decisions() const;
    // What the run stopped to ask (`stop`), scrubbed; empty when it did not.
    [[nodiscard]] std::vector<Question> pending() const;

private:
    boost::asio::awaitable<CallOutcome> answer(provider::ToolCall call);
    void tell(const std::vector<Decision>& decisions) const;

    Asker* asker_;
    AskMode mode_;
    std::function<bool()> work_begun_;
    std::function<std::string(std::string_view)> scrub_;
    std::function<void(std::string_view)> heard_;
    mutable std::mutex mutex_;
    std::vector<Decision> decisions_;
    std::vector<Question> pending_;
};

// The tool error a worker's `ask` gets: main talks to the user (decision 017).
inline constexpr std::string_view kWorkerAsk =
    "workers never ask the user: report the gap to main (Status: blocked, the question under "
    "Not done), or decide it and say so";

} // namespace lol::agent
