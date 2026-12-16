#pragma once

#include "lol/agent/toolset.hpp"

#include <boost/asio/awaitable.hpp>

#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

// `ask` (contracts § 3, 10-ui § Up-front picks): the one way to ask the user, once per run and
// before its first change.
namespace lol::agent {

struct Question {
    std::string text;
    std::vector<std::string> options; // 2 to 4, the recommended one first
    std::string why;
};

struct Decision {
    std::string question;
    std::string answer;
    bool by_user = false; // false: the default, because nobody answered

    bool operator==(const Decision&) const = default;
};

// `Pricing page style: match the docs site (default)`
[[nodiscard]] std::string decision_line(const Decision& decision);

// Where the user is. Cancelling `ask` (Esc) takes the questions off the screen.
class Asker {
public:
    Asker() = default;
    Asker(const Asker&) = delete;
    Asker& operator=(const Asker&) = delete;
    Asker(Asker&&) = delete;
    Asker& operator=(Asker&&) = delete;
    virtual ~Asker() = default;

    // One decision per question, in order. Ends by itself when nobody answers.
    virtual boost::asio::awaitable<std::vector<Decision>> ask(std::vector<Question> questions) = 0;
    // What the run goes by, answered or not, for its report.
    virtual void decided(const std::vector<Decision>& decisions) = 0;
};

// The state of `ask` in one run. Any thread.
class Asking {
public:
    // `work_begun`: too late to ask. `may_ask`: the user just started this run. Otherwise the
    // recommended options are taken at once, or `earlier`, when this run was asked before. `scrub`
    // takes keys out of the answers.
    Asking(Asker& asker,
           bool may_ask,
           std::vector<Decision> earlier,
           std::function<bool()> work_begun,
           std::function<std::string(std::string_view)> scrub);

    [[nodiscard]] LocalTool tool();

    [[nodiscard]] std::vector<Decision> decisions() const;

private:
    boost::asio::awaitable<CallOutcome> answer(provider::ToolCall call);

    Asker& asker_;
    bool may_ask_;
    std::function<bool()> work_begun_;
    std::function<std::string(std::string_view)> scrub_;
    mutable std::mutex mutex_;
    std::vector<Decision> decisions_;
    bool asked_ = false; // in this run, since it last started
};

} // namespace lol::agent
