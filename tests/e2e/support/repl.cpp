#include "repl.hpp"

#include <catch2/catch_test_macros.hpp>

#include <csignal>
#include <format>
#include <stdexcept>
#include <utility>

namespace lol::e2e {

using namespace std::chrono_literals;

namespace {

template <class T>
T need(std::expected<T, std::string> value) {
    if (!value) {
        throw std::runtime_error(value.error());
    }
    return std::move(*value);
}

} // namespace

std::string report(std::string_view text) {
    return std::format(
        "{}\nChanged: nothing.\nVerified: nothing to run.\nDeferred: nothing.\nNext: nothing.",
        text);
}

Repl::Repl(const ScriptedModel& model)
    : provider_(need(FakeProvider::start(model.responder())))
    , repo_(need(FixtureRepo::create("calc", {.with_origin = false})))
    , world_(provider_->base_url()) {
}

Repl::Repl(Responder responder)
    : provider_(need(FakeProvider::start(std::move(responder))))
    , repo_(need(FixtureRepo::create("calc", {.with_origin = false})))
    , world_(provider_->base_url()) {
}

void Repl::start(std::vector<std::string> args,
                 std::string_view typed_ahead,
                 const std::function<void(bool)>& on_terminal_check) {
    launch(std::move(args), typed_ahead);
    // The screen can draw the prompt before the editor takes the tty. Redraw counts are not
    // readiness: wait for both the prompt and the editor's mode within one deadline.
    const bool ready = reads_until(60s, [&] {
        if (!child().out().contains("❯")) {
            return false;
        }
        const bool raw = child().raw_terminal();
        if (on_terminal_check) {
            on_terminal_check(raw);
        }
        return raw;
    });
    INFO("REPL startup output:\n" << child().out());
    REQUIRE(ready);
}

void Repl::launch(std::vector<std::string> args, std::string_view typed_ahead) {
    child_ = std::make_unique<Child>(need(world_.start(repo_.root(), std::move(args), true)));
    mark_ = 0;
    terminal_ = std::make_unique<ui::test::Vt>(static_cast<std::size_t>(kTerminalRows),
                                               static_cast<std::size_t>(kTerminalCols));
    read_ = 0;
    seen_mark_ = 0;
    if (!typed_ahead.empty()) {
        REQUIRE(child_->wait_for_output("\x1b[?2004h", 60s)); // lol's first word to the terminal
        REQUIRE(child_->write(typed_ahead));
    }
}

bool Repl::reads_until(std::chrono::milliseconds limit, const std::function<bool()>& done) {
    return child().read_until(limit, done);
}

void Repl::press(std::string_view keys) {
    REQUIRE(reads_until(60s, [this] { return child().raw_terminal(); }));
    REQUIRE(child().write(keys));
}

void Repl::press_alone(std::string_view keys) {
    press(keys);
    REQUIRE(reads_until(60s, [this] { return child().input_read(); }));
}

void Repl::type(std::string_view line) {
    press(std::string{line} + "\r");
}

void Repl::esc() {
    press_alone("\x1b"); // the pause counts from when lol has it
    (void)reads_until(400ms, [] { return false; });
}

bool Repl::reaches(const Gate& gate) {
    return reads_until(60s, [&gate] { return std::filesystem::exists(gate.reached()); });
}

void Repl::look() {
    const auto& out = child().out();
    terminal_->feed(std::string_view{out}.substr(read_));
    read_ = out.size();
}

void Repl::mark() {
    // Not in the middle of an update of the screen: the rest of it would count as new.
    (void)reads_until(1s, [&] {
        look();
        const std::string_view out = child().out();
        const auto begun = out.rfind("\x1b[?2026h");
        const auto ended = out.rfind("\x1b[?2026l");
        return begun == std::string_view::npos ||
               (ended != std::string_view::npos && ended > begun);
    });
    mark_ = child().out().size();
    seen_mark_ = terminal_->seen().size();
}

std::string Repl::since() {
    const auto seen = rows();
    return child().out().substr(mark_) + "\n" + seen;
}

std::string Repl::rows() {
    look();
    return terminal_->seen().substr(seen_mark_);
}

bool Repl::shows(std::string_view text, std::chrono::milliseconds limit) {
    const bool shown = reads_until(limit, [&] {
        look();
        return std::string_view{child().out()}.substr(mark_).contains(text) ||
               std::string_view{terminal_->seen()}.substr(seen_mark_).contains(text);
    });
    if (!shown) {
        UNSCOPED_INFO("never shown: " << text << "\nafter the mark:\n" << since());
    }
    return shown;
}

bool Repl::stays_quiet(std::size_t so_far) {
    return !reads_until(1500ms, [&] { return asked().size() != so_far; });
}

bool Repl::sends(std::string_view text, std::chrono::milliseconds limit) {
    const bool sent = reads_until(limit, [&] { return asked_with(text) > 0; });
    if (!sent) {
        UNSCOPED_INFO("never sent: " << text);
    }
    return sent;
}

bool Repl::left() {
    if (!child().wait(20s)) {
        UNSCOPED_INFO("REPL did not exit within 20 seconds");
        return false;
    }
    const bool cooked = child().cooked_terminal();
    if (!cooked) {
        UNSCOPED_INFO("REPL exited without restoring cooked terminal mode");
    }
    return cooked;
}

bool Repl::quit() {
    const auto exit = e2e::quit(child());
    return exit && exit->code == 0;
}

void Repl::kill() {
    child().signal(SIGKILL);
    REQUIRE(child().wait(std::chrono::seconds{10}).has_value());
}

std::vector<std::string> Repl::asked() const {
    std::vector<std::string> bodies;
    for (const auto& r : provider_->requests()) {
        if (r.method == "POST") {
            bodies.push_back(r.body);
        }
    }
    return bodies;
}

std::size_t Repl::asked_with(std::string_view text) const {
    return provider_->posts_with(text);
}

} // namespace lol::e2e
