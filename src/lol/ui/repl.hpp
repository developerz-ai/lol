#pragma once

#include "lol/ui/error.hpp"
#include "lol/ui/pastes.hpp"
#include "lol/ui/picks.hpp"
#include "lol/ui/screen.hpp"
#include "lol/ui/suggest.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The prompt: isocline line editing with a list of the `/commands` that fit what is typed, and Tab
// completion for `@path` and `@<agent>` (01-cli § Keys, 10-ui § Layout). Its history, up to 200
// lines, goes on over all sessions of the process; the lines of earlier ones are the app's to keep
// (ReplHandler::earlier): isocline's own file is never written, as a prompt can hold a key. The
// input is always live: what is typed while the agent works is handed over at once and the app
// queues it.
namespace lol::ui {

// One submitted line, classified.
// `{}` keeps GCC's -Wmissing-field-initializers quiet for designated initializers that
// leave fields out; clang-tidy calls it redundant.
// NOLINTBEGIN(readability-redundant-member-init)
struct Input {
    enum class Kind : std::uint8_t {
        prompt,  // plain text (it may hold `@path` attachments; the agent layer expands them)
        command, // `/name args`: name without the slash
        shell,   // `!cmd`
        mention, // `@agent text`: mail to one live subagent
    };
    Kind kind = Kind::prompt;
    std::string name{}; // command name or agent name
    std::string text{}; // the prompt, the command's arguments, the shell command, the message
    // The whole line as it stood on the prompt, long pastes as their marks: to show it, and for
    // ReplHandler::recall(). classify() leaves it empty.
    std::string typed{};
    // The same line with what is behind the marks, for ReplHandler::earlier() of a later lol.
    std::vector<Pastes::Piece> pieces{};
    // It came from ReplHandler::sent(): what stands on the prompt has nothing to do with it.
    bool sent = false;

    friend bool operator==(const Input&, const Input&) = default;
};

// NOLINTEND(readability-redundant-member-init)

// `agents`: the live subagents' names, so `@worker:src/net use the pool` is mail and
// `@src/x.cpp explain` is a prompt with an attachment. `commands`: those there are, so
// `/release.v2` is one and `/notes.txt is empty` a prompt. A plain name is a command also when
// nobody has it: a slip is answered, not sent to a model.
[[nodiscard]] Input classify(std::string_view line,
                             std::span<const std::string> agents,
                             std::span<const Command> commands = {});

// NOLINTBEGIN(readability-redundant-member-init)
struct CompletionSource {
    std::vector<Command> commands{};   // built-in and imported, as their list has them
    std::vector<std::string> agents{}; // live subagents
    std::filesystem::path root{};      // `@path` is relative to this
};

// NOLINTEND(readability-redundant-member-init)

// NOLINTBEGIN(readability-redundant-member-init)
struct Completion {
    std::string replacement{}; // replaces the last `delete_before` bytes before the cursor
    std::string display{};     // what the menu shows
    std::size_t delete_before = 0;

    friend bool operator==(const Completion&, const Completion&) = default;
};

// NOLINTEND(readability-redundant-member-init)

inline constexpr std::size_t kMaxCompletions = 50;

// Completions for the word before the cursor, when it begins with `@`: agents, then files and
// directories under `root`.
[[nodiscard]] std::vector<Completion> complete(std::string_view before_cursor,
                                               const CompletionSource& source);

// Keys the REPL hands to the app while the user edits.
enum class ReplKey : std::uint8_t {
    expand_tool, // Ctrl-O: the last tool lines, expanded
    agent_table, // Ctrl-T: every agent with tokens in/out/cached, model, cost
    pulse,       // Ctrl-S: a progress pulse now
};

// What the REPL reports to the app; called on the REPL's thread (the one in Repl::run).
class ReplHandler {
public:
    ReplHandler() = default;
    ReplHandler(const ReplHandler&) = delete;
    ReplHandler& operator=(const ReplHandler&) = delete;
    ReplHandler(ReplHandler&&) = delete;
    ReplHandler& operator=(ReplHandler&&) = delete;
    virtual ~ReplHandler() = default;

    // A line was entered. While the agent works, the app queues it for the next tool boundary.
    virtual void submit(Input input) = 0;
    // Esc (or Ctrl-C) on an empty prompt while the agent works: stop the current step now.
    virtual void interrupt() = 0;
    virtual void key(ReplKey key) = 0;
    // ↑ on an empty prompt: take the last queued message back out of the queue, as the line the
    // user typed; the prompt then holds it, ready to edit. nullopt when nothing is queued (the
    // editor walks the history instead).
    [[nodiscard]] virtual std::optional<std::string> recall() = 0;

    // Asked for once in a process, at the first key that goes back in the history: the lines
    // entered here in earlier ones, newest first, each as Input::pieces had it.
    [[nodiscard]] virtual std::vector<std::vector<Pastes::Piece>> earlier() { return {}; }

    // True while something runs that interrupt() stops.
    [[nodiscard]] virtual bool busy() const = 0;

    // An arrow or Enter on an empty prompt, for the questions on the screen: false = there are
    // none, and the key does what it always does.
    [[nodiscard]] virtual bool pick(PicksKey /*key*/) { return false; }

    // What stands on the prompt changed.
    virtual void typing(std::string_view /*input*/) {}

    // ReplOptions::wake is readable. The next line entered somewhere else than on this prompt,
    // which is submitted as if it was pasted here and entered; nullopt when there is none (any
    // more), and then `wake` is readable no longer.
    [[nodiscard]] virtual std::optional<std::string> sent() { return std::nullopt; }

    // True once the app is done with this REPL (it goes on in another session): run() returns.
    [[nodiscard]] virtual bool leaving() const { return false; }
};

// What the user entered, as the scrollback keeps it: a blank row, then the text in bold behind the
// prompt's mark, so a reader who scrolls back finds where each ask begins.
[[nodiscard]] std::vector<std::string> asked_rows(std::string_view line, const Style& style);

// Whether the line editor works on a terminal of this kind (the raw getenv("TERM")). Where it does
// not, it reads plain lines, which the terminal itself echoes and edits.
[[nodiscard]] bool can_edit(const char* term) noexcept;

// NOLINTBEGIN(readability-redundant-member-init)
struct ReplOptions {
    bool color = true;
    std::chrono::milliseconds quit_window{2000}; // Ctrl-C twice this close quits
    std::string typed{}; // read from the terminal before the prompt was there: taken first
    int wake = -1;       // readable while ReplHandler::sent() has something; -1: it never has
};

// NOLINTEND(readability-redundant-member-init)

// isocline keeps process-wide state, so there is one Repl at a time (Code::busy otherwise).
class Repl {
public:
    // `pastes` outlives every Repl of the process: its history is one, and can show marks.
    [[nodiscard]] static std::expected<std::unique_ptr<Repl>, Error>
    create(Screen& screen, ReplHandler& handler, Pastes& pastes, ReplOptions options);

    Repl(const Repl&) = delete;
    Repl& operator=(const Repl&) = delete;
    Repl(Repl&&) = delete;
    Repl& operator=(Repl&&) = delete;
    ~Repl();

    // Replaces what is offered (commands imported, agents started): from the next key on.
    void set_completions(CompletionSource source);

    // Puts a line that was not entered here (`lol "<prompt>"`) into the history, as the newest, and
    // returns it as Input::pieces.
    std::vector<Pastes::Piece> remember(std::string_view line);

    // Reads lines on this thread until Ctrl-D on an empty prompt, Ctrl-C twice within the quit
    // window, `/exit`, or a handler that is leaving(). Keys: Esc on an empty prompt interrupts a
    // running turn (on text it clears it, on an older line it goes back to the draft); Ctrl-C
    // clears text, else interrupts and arms quit; Enter on an empty prompt does nothing; ↑ on an
    // empty prompt recalls the last queued message, else ↑ in the first row walks to the older
    // lines entered and ↓ in the last one back, each line as it was left on this prompt; Ctrl-O,
    // Ctrl-T, Ctrl-S go to the handler. While a command is typed, ↑, ↓, Tab and Enter are its
    // list's.
    // A line that is sent() goes through between two keys: the prompt keeps its text and cursor.
    [[nodiscard]] std::expected<void, Error> run();

    // The key decision, separate from isocline so it is testable: what `key` (an ASCII code) does
    // with `input` on the prompt at `now`.
    enum class KeyAction : std::uint8_t {
        pass,    // the editor handles it
        handled, // consumed
        replace, // consumed; the prompt now holds replacement()
        enter,   // consumed; replacement() is the line entered
        quit,    // end run()
    };
    [[nodiscard]] KeyAction
    on_key(long key, std::string_view input, std::chrono::steady_clock::time_point now);

    // The text of a KeyAction::replace or enter.
    [[nodiscard]] const std::string& replacement() const noexcept { return replacement_; }

    // Editor callbacks (public for isocline's C hooks): what Tab offers, and the input as shown.
    [[nodiscard]] std::vector<Completion> completions_for(std::string_view before_cursor) const;
    // It draws (Screen::editor_draws, with what that returns), and it has drawn.
    [[nodiscard]] std::size_t on_draw(std::string_view input, std::size_t rows);
    void on_drawn(std::size_t rows, Cell cursor);
    // What on_key() said to `key` is about to be done.
    void after_key(long key, KeyAction action, std::string_view input);
    // The terminal's answer to where the cursor is.
    void on_cursor(std::size_t row);
    // ReplOptions::wake is readable: true when a line came, for which the editor has to stop.
    [[nodiscard]] bool on_wake();
    // What a paste (its raw bytes) puts on the prompt that now holds `input`: the text or its mark.
    [[nodiscard]] const std::string& on_paste(std::string_view bytes, std::string_view input);

private:
    Repl(Screen& screen, ReplHandler& handler, Pastes& pastes, ReplOptions options);

    void note(std::string_view text);
    void add_earlier();
    // What pasting `line` puts on the prompt: a long one stands behind its mark.
    [[nodiscard]] std::string as_pasted(std::string_view line);
    [[nodiscard]] CommandList fitting(std::string_view input) const;
    [[nodiscard]] std::optional<KeyAction> on_list_key(long key, std::string_view input);

    Screen& screen_;
    ReplHandler& handler_;
    Pastes& pastes_;
    ReplOptions options_;
    bool editing_; // can_edit() this terminal
    mutable std::mutex mutex_;
    CompletionSource source_;
    std::optional<std::chrono::steady_clock::time_point> quit_armed_;
    std::string replacement_;
    std::string pasted_;                // what on_paste() returned last
    std::string typed_;                 // the input as the handler last heard of it
    CommandList list_;                  // under the prompt
    bool typing_ = false;               // by hand: not from the history, the queue or a paste
    bool entered_ = false;              // replacement_ is the line entered
    std::optional<std::string> sent_;   // the line the editor stopped for; the draft stays its own
    std::optional<std::string> ending_; // the input the editor is about to draw last
    std::optional<Error> screen_error_; // a failed screen write inside an isocline callback
};

} // namespace lol::ui
