#pragma once

#include "../../support/ui_fakes.hpp"
#include "fake_provider.hpp"
#include "fixture_repo.hpp"
#include "lol.hpp"
#include "scripted_model.hpp"

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace lol::e2e {

// What a report must hold so the run goes to the judge at once.
[[nodiscard]] std::string report(std::string_view text);

// Polls `done` until it holds or `limit` passed; its last answer.
[[nodiscard]] bool within(std::chrono::milliseconds limit, const std::function<bool()>& done);

// A shell command that holds a run at one point: `command()` tells the test it started and then
// waits to be let go, so no test depends on how fast anything is.
class Gate {
public:
    Gate(std::filesystem::path dir, std::string name);

    // `then` runs once the gate is open.
    [[nodiscard]] std::string command(std::string_view then = "true") const;
    // The JSON input of a bash call running command().
    [[nodiscard]] std::string bash(std::string_view then = "true") const;

    [[nodiscard]] std::filesystem::path reached() const { return dir_ / (name_ + ".reached"); }

    void open() const;

private:
    std::filesystem::path dir_;
    std::string name_;
};

// lol's REPL on a pty against the scripted model, in a fixture repo.
class Repl {
public:
    // The script is complete before this: the first request may come at once.
    explicit Repl(const ScriptedModel& model);
    // A model of the test's own: `responder` answers every request.
    explicit Repl(Responder responder);

    LolWorld& world() { return world_; }

    [[nodiscard]] const std::filesystem::path& root() const { return repo_.root(); }

    [[nodiscard]] FixtureRepo& repo() { return repo_; }

    // Starts `lol args…` and waits for the prompt. Call after any set-up of the repo or home.
    // `typed_ahead` reaches the terminal as soon as lol has it, before the prompt.
    void start(std::vector<std::string> args = {}, std::string_view typed_ahead = {});
    // The same without waiting for the prompt: a picker may come first.
    void launch(std::vector<std::string> args, std::string_view typed_ahead);
    // A line, then Enter; both wait until the editor reads the keyboard.
    void type(std::string_view line);
    void press(std::string_view keys);
    // Keys, and the wait until lol has read them: the next ones come to it in another read.
    void press_alone(std::string_view keys);
    // Esc, and the pause that tells it from the start of an escape sequence.
    void esc();
    // A command waits at `gate`. Reads the terminal meanwhile: lol blocks once it is full.
    [[nodiscard]] bool reaches(const Gate& gate);
    // The text showed up on the terminal after the last mark(): in the bytes, or in a row as it
    // then stood, since of a row that changed lol writes only the columns that did.
    [[nodiscard]] bool shows(std::string_view text,
                             std::chrono::milliseconds limit = std::chrono::seconds{60});

    // Reads the terminal until `done` holds or `limit` passed; its last answer.
    [[nodiscard]] bool reads_until(std::chrono::milliseconds limit,
                                   const std::function<bool()>& done);

    // The run is over, so the REPL takes what runs between two: "judge: met" and the report come
    // a moment before that.
    [[nodiscard]] bool done() { return shows("\x1b]2;✓ lol"); }

    [[nodiscard]] bool stopped() { return shows("\x1b]2;✗ lol"); }

    // Only what comes from here on counts for shows() and since().
    void mark();

    // The bytes, then the rows as each update left them.
    [[nodiscard]] std::string since();

    [[nodiscard]] const std::string& out() { return child().out(); }

    void signal(int sig) { child().signal(sig); }

    // lol is gone, and its terminal edits and echoes lines again.
    [[nodiscard]] bool left();

    // /exit, and whether lol left with 0.
    [[nodiscard]] bool quit();

    // kill -9, as a closed machine or an OOM does it.
    void kill();

    // The model requests so far (the model list not counted), and those that hold `text`.
    [[nodiscard]] std::vector<std::string> asked() const;
    [[nodiscard]] std::size_t asked_with(std::string_view text) const;
    // Reads the terminal until a model request holds `text`: in the run at work or the next one.
    [[nodiscard]] bool sends(std::string_view text,
                             std::chrono::milliseconds limit = std::chrono::seconds{60});

private:
    [[nodiscard]] Child& child() { return *child_; }

    // The terminal reads what came.
    void look();

    std::unique_ptr<FakeProvider> provider_;
    FixtureRepo repo_;
    LolWorld world_;
    std::unique_ptr<Child> child_;
    std::size_t mark_ = 0;
    std::unique_ptr<ui::test::Vt> terminal_;
    std::size_t read_ = 0;      // bytes of out() the terminal has
    std::size_t seen_mark_ = 0; // of its seen()
};

} // namespace lol::e2e
