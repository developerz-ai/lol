#pragma once

#include <chrono>
#include <cstddef>
#include <deque>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace lol::agent {

class Observer;

struct Mail {
    std::string from;
    std::string text;
    // From "user", but not their words: the output of a `!cmd` they ran. It asks for nothing.
    bool note = false;
};

// One participant's inbox. Many writers (other agents, the REPL), one reader (the owner's
// loop, at its tool boundaries).
class Mailbox {
public:
    // False: its owner has left and looks no more (PostOffice::leave), so nothing was put in.
    bool post(Mail mail);
    [[nodiscard]] std::vector<Mail> drain();
    // When its owner last looked, which it does at every tool boundary; the epoch: never yet.
    [[nodiscard]] std::chrono::steady_clock::time_point looked_at() const;
    // Unread again, before what came since.
    void put_back(std::vector<Mail> mail);
    [[nodiscard]] bool empty() const;
    // Unread mail, all of it or from `sender`.
    [[nodiscard]] std::size_t count() const;
    [[nodiscard]] std::size_t count(std::string_view sender) const;
    // The user typed a line that waits here unread.
    [[nodiscard]] bool user_waits() const;

    // Called after every post and every let go of expect(), from any thread, outside the lock.
    void on_post(std::function<void()> waker);
    // The same beside it, until the returned hold goes. One that runs just then still ends.
    [[nodiscard]] std::shared_ptr<void> listen(std::function<void()> listener);

    // A background agent whose report will arrive here holds this until it has posted it.
    [[nodiscard]] static std::shared_ptr<void> expect(std::shared_ptr<Mailbox> self);
    [[nodiscard]] std::size_t expected() const;

private:
    friend class PostOffice;

    void set_open(bool open);
    void wake();

    mutable std::mutex mu_;
    std::deque<Mail> queue_;
    bool open_ = true;
    std::size_t expected_ = 0;
    std::chrono::steady_clock::time_point looked_at_{};
    std::function<void()> waker_;
    std::vector<std::weak_ptr<std::function<void()>>> listeners_;
};

// Routes `send` and typed input between participants (docs/idea/05 § Mailbox). Mail is advice:
// it never changes who owns which files.
class PostOffice {
public:
    explicit PostOffice(Observer& observer) : observer_(observer) {}

    // The returned box stays valid while anyone holds it, also after `leave`.
    std::shared_ptr<Mailbox> join(std::string name);
    // Re-registers an existing box (an agent back for a follow-up keeps its inbox).
    void attach(std::string name, std::shared_ptr<Mailbox> box);
    // Its box takes nothing from here on: what was "delivered" is there for one last drain().
    void leave(std::string_view name);
    // The box of a live participant, else null.
    [[nodiscard]] std::shared_ptr<Mailbox> box(std::string_view name) const;

    // `to` = "main" | "<agent name>" | "all" (everyone but the sender). The result is the
    // tool's answer; an unknown recipient lists the live ones.
    [[nodiscard]] std::expected<std::string, std::string>
    send(std::string_view from, std::string_view to, std::string_view text);

    [[nodiscard]] std::vector<std::string> names() const;

private:
    Observer& observer_;
    mutable std::mutex mu_;
    std::map<std::string, std::shared_ptr<Mailbox>, std::less<>> boxes_;
};

// `<lol-reminder>✉ from <sender>: …</lol-reminder>`, one per mail (contracts § 3). Behind a line
// the user typed a second reminder says what it is: main read "also improve how it's working" at
// the end of a tool result and never came to it. Of its own, so whoever keeps the line
// (compact.hpp, lasting_in) has the user's words alone.
[[nodiscard]] std::string render_mail(const Mail& mail);

} // namespace lol::agent
