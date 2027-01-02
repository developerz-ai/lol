#include "lol/ui/repl.hpp"

#include "lol/ui/terminal.hpp"
#include "lol/ui/text.hpp"

#include <isocline.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::ui {

namespace {

// isocline's state is process-wide: one Repl owns it at a time.
std::atomic<bool> g_repl_live{false}; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

constexpr long kCtrlC = 3;
constexpr long kCtrlD = 4;
constexpr long kCtrlG = 7;
constexpr long kTab = 9;
constexpr long kEnter = 13;
constexpr long kCtrlN = 14;
constexpr long kCtrlO = 15;
constexpr long kCtrlP = 16;
constexpr long kCtrlR = 18;
constexpr long kCtrlS = 19;
constexpr long kCtrlT = 20;
constexpr long kEsc = 27;
constexpr long kUp = IC_KEY_UP;
constexpr long kDown = IC_KEY_UP + 1; // in the order of isocline's tty.h
constexpr long kLeft = IC_KEY_UP + 2;
constexpr long kRight = IC_KEY_UP + 3;
constexpr long kCtrlL = 12;
constexpr long kF1 = IC_KEY_UP + 11; // isocline's tty.h: KEY_F1 = KEY_VIRT + 11

constexpr long kHistoryKept = 200; // isocline takes no more

// Until it is told so, isocline's history has room for no line at all, and told again it forgets
// those it has. Without a file: what was typed stays in this process.
void open_history() {
    static std::once_flag once;
    std::call_once(once, [] { ic_set_history(nullptr, kHistoryKept); });
}

// The editor waits for a key in read(2), which isocline's handlers (SA_RESTART) have begin anew. A
// signal that ends lol ends that wait: ThreadSanitizer, up to GCC 14 and Clang 18, runs the handler
// of a signal that comes in a read only once the read is back, so lol lived on until the next key.
// In any other build the handler runs at once, and this changes nothing.
void let_signals_end_the_wait() noexcept {
    for (const int sig : {SIGTERM, SIGHUP, SIGINT, SIGQUIT}) {
        struct sigaction now{};
        if (::sigaction(sig, nullptr, &now) == 0 && (now.sa_flags & SA_RESTART) != 0) {
            now.sa_flags &= ~SA_RESTART;
            ::sigaction(sig, &now, nullptr);
        }
    }
}

std::string_view trim_left(std::string_view s) noexcept {
    const auto b = s.find_first_not_of(" \t");
    return b == std::string_view::npos ? std::string_view{} : s.substr(b);
}

std::string_view trim(std::string_view s) noexcept {
    s = trim_left(s);
    const auto e = s.find_last_not_of(" \t\r\n");
    return e == std::string_view::npos ? std::string_view{} : s.substr(0, e + 1);
}

bool command_char(char c) noexcept {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_' || c == ':';
}

// The first word and the rest, trimmed.
std::pair<std::string_view, std::string_view> split_word(std::string_view s) noexcept {
    const auto end = std::min(s.find_first_of(" \t\n"), s.size());
    return {s.substr(0, end), trim(s.substr(end))};
}

// The editor writes what Tab offers to the terminal as it is.
bool plain(std::string_view name) {
    return !name.contains('\n') && text::sanitize(name) == name;
}

void add_paths(std::vector<Completion>& out,
               std::string_view token,
               std::string_view query,
               const std::filesystem::path& root) {
    const auto slash = query.rfind('/');
    const auto dir =
        slash == std::string_view::npos ? std::string_view{} : query.substr(0, slash + 1);
    const auto base = slash == std::string_view::npos ? query : query.substr(slash + 1);
    const bool show_hidden = base.starts_with('.');

    const auto slots = kMaxCompletions - std::min(out.size(), kMaxCompletions);
    if (slots == 0) {
        return;
    }
    std::error_code ec;
    const auto folder = root / std::filesystem::path{dir};
    std::filesystem::directory_iterator it{folder, ec};
    // Only the `slots` smallest names are kept (a max-heap), and only they are stat'ed: Tab in a
    // huge directory stays fast and small.
    std::vector<std::string> names;
    for (; !ec && it != std::filesystem::directory_iterator{}; it.increment(ec)) {
        auto name = it->path().filename().string();
        if (!name.starts_with(base) || (name.starts_with('.') && !show_hidden) || !plain(name) ||
            name.contains(' ')) { // `@a b.txt` is the file `a`
            continue;
        }
        if (names.size() == slots) {
            if (name >= names.front()) {
                continue;
            }
            std::ranges::pop_heap(names);
            names.back() = std::move(name);
        } else {
            names.push_back(std::move(name));
        }
        std::ranges::push_heap(names);
    }
    if (ec) {
        return; // an unreadable directory has nothing to offer: not an error to report
    }
    std::ranges::sort_heap(names);
    for (const auto& name : names) {
        std::error_code kind_ec;
        const auto shown =
            name + (std::filesystem::is_directory(folder / name, kind_ec) ? "/" : "");
        out.push_back({"@" + std::string{dir} + shown, shown, token.size()});
    }
}

} // namespace

Input classify(std::string_view line,
               std::span<const std::string> agents,
               std::span<const Command> commands) {
    const auto body = trim(line);
    if (body.starts_with('/')) {
        const auto [word, rest] = split_word(body.substr(1));
        if ((!word.empty() && std::ranges::all_of(word, command_char)) ||
            std::ranges::contains(commands, word, &Command::name)) {
            return {
                .kind = Input::Kind::command, .name = std::string{word}, .text = std::string{rest}};
        }
    } else if (body.starts_with('!') && body.size() > 1) {
        return {.kind = Input::Kind::shell, .name = {}, .text = std::string{trim(body.substr(1))}};
    } else if (body.starts_with('@')) {
        const auto [word, rest] = split_word(body.substr(1));
        if (!rest.empty() && std::ranges::find(agents, word) != agents.end()) {
            return {
                .kind = Input::Kind::mention, .name = std::string{word}, .text = std::string{rest}};
        }
    }
    // The first line of pasted code keeps its indentation.
    const auto text = line.substr(0, line.find_last_not_of(" \t\r\n") + 1);
    return {.kind = Input::Kind::prompt, .name = {}, .text = std::string{text}};
}

std::vector<std::string> asked_rows(std::string_view line, const Style& style) {
    std::vector<std::string> out(1);
    const auto shown = text::sanitize(line); // outlives the views lines() returns
    for (const auto l : text::lines(shown)) {
        out.push_back(style.paint(Tone::dim, out.size() == 1 ? "❯ " : "  ") +
                      style.paint(Tone::bold, l));
    }
    return out;
}

bool can_edit(const char* term) noexcept {
    // isocline's own rule (term_is_interactive), an empty TERM included.
    return term == nullptr ||
           !std::string_view{"dumb|DUMB|cons25|CONS25|emacs|EMACS"}.contains(term);
}

std::vector<Completion> complete(std::string_view before_cursor, const CompletionSource& source) {
    std::vector<Completion> out;
    const auto space = before_cursor.find_last_of(" \t\n");
    const auto token =
        space == std::string_view::npos ? before_cursor : before_cursor.substr(space + 1);
    if (token.starts_with('@')) {
        const auto query = token.substr(1);
        for (const auto& a : source.agents) {
            if (a.starts_with(query) && out.size() < kMaxCompletions) {
                out.push_back({"@" + a + " ", "@" + a, token.size()});
            }
        }
        add_paths(out, token, query, source.root);
    }
    std::erase_if(out, [](const Completion& c) { return !plain(c.replacement); });
    return out;
}

namespace {

// `[` starts markup in the editor's menu.
std::string unmarked(std::string_view display) {
    std::string out;
    for (const char c : display) {
        if (c == '[' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    return out;
}

std::optional<PicksKey> picks_key(long key) {
    switch (key) {
    case kUp:
        return PicksKey::up;
    case kDown:
        return PicksKey::down;
    case kLeft:
        return PicksKey::left;
    case kRight:
        return PicksKey::right;
    case kEnter:
        return PicksKey::enter;
    default:
        return std::nullopt;
    }
}

void complete_hook(ic_completion_env_t* cenv, const char* prefix) {
    const auto* repl = static_cast<const Repl*>(ic_completion_arg(cenv));
    for (const auto& c : repl->completions_for(prefix)) {
        if (!ic_add_completion_prim(cenv,
                                    c.replacement.c_str(),
                                    unmarked(c.display).c_str(),
                                    nullptr,
                                    static_cast<long>(c.delete_before),
                                    0)) {
            return; // isocline asked to stop (enough completions)
        }
    }
}

// Before it draws, with `row` -1, and after.
long rows_hook(const char* input, long rows, long row, long col, void* arg) {
    auto* repl = static_cast<Repl*>(arg);
    const auto count = static_cast<std::size_t>(rows);
    if (row < 0) {
        return static_cast<long>(repl->on_draw(input, count));
    }
    repl->on_drawn(count,
                   {.row = static_cast<std::size_t>(row), .col = static_cast<std::size_t>(col)});
    return rows;
}

ic_key_action_t key_hook(long key, const char* input, void* arg) {
    auto* repl = static_cast<Repl*>(arg);
    const auto action = repl->on_key(key, input, std::chrono::steady_clock::now());
    repl->after_key(key, action, input);
    switch (action) {
    case Repl::KeyAction::pass:
        return IC_KEY_DEFAULT;
    case Repl::KeyAction::handled:
        return IC_KEY_HANDLED;
    case Repl::KeyAction::replace:
        ic_set_input(repl->replacement().c_str());
        return IC_KEY_HANDLED;
    case Repl::KeyAction::enter:
    case Repl::KeyAction::quit:
        return IC_KEY_STOP;
    }
    return IC_KEY_DEFAULT;
}

ic_key_action_t wake_hook(void* arg) {
    return static_cast<Repl*>(arg)->on_wake() ? IC_KEY_STOP : IC_KEY_HANDLED;
}

const char* paste_hook(const char* text, long len, const char* input, void* arg) {
    return static_cast<Repl*>(arg)->on_paste({text, static_cast<std::size_t>(len)}, input).c_str();
}

} // namespace

Repl::Repl(Screen& screen, ReplHandler& handler, Pastes& pastes, ReplOptions options)
    : screen_(screen)
    , handler_(handler)
    , pastes_(pastes)
    , options_(std::move(options))
    , editing_(can_edit(std::getenv("TERM"))) { // NOLINT(concurrency-mt-unsafe)
}

std::expected<std::unique_ptr<Repl>, Error>
Repl::create(Screen& screen, ReplHandler& handler, Pastes& pastes, ReplOptions options) {
    if (g_repl_live.exchange(true)) {
        return std::unexpected(
            Error{.code = Code::busy, .message = "a prompt is already running", .fix = ""});
    }
    std::unique_ptr<Repl> repl{new Repl{screen, handler, pastes, std::move(options)}};
    // Without its editor isocline keeps what it writes to itself until lol ends: the screen has the
    // prompt then.
    ic_set_prompt_marker(repl->editing_ ? "❯ " : "", "  ");
    if (repl->editing_) {
        let_signals_end_the_wait(); // isocline's first call, above, put its handlers there
    }
    ic_enable_color(repl->options_.color);
    ic_enable_hint(false); // hints and inline help draw rows the Screen does not track
    ic_enable_inline_help(false);
    ic_enable_brace_matching(false);
    ic_enable_brace_insertion(false); // a prompt is prose: `(` must not grow a `)`
    ic_enable_beep(false);
    // What Tab's menu has marked and Ctrl-R found: isocline's near-white cannot be read on a light
    // window.
    ic_style_def("ic-emphasis", "b");
    ic_style_def("ic-diminish", "");
    ic_enable_multiline(true);
    // Once it has begun, a key or a paste mark may come in pieces, over a slow line: a paste whose
    // mark is given up on is keys, and its first line break sends it. isocline takes no wait over
    // 1 s. Only a lone Esc is told by the short wait.
    ic_set_tty_esc_delay(100, 1000);
    open_history();
    ic_set_default_completer(&complete_hook, repl.get());
    ic_set_key_handler(&key_hook, repl.get());
    ic_set_paste_handler(&paste_hook, repl.get());
    ic_set_rows_handler(&rows_hook, repl.get());
    if (repl->options_.wake >= 0) {
        ic_set_wake_handler(repl->options_.wake, &wake_hook, repl.get());
    }
    if (const auto& typed = repl->options_.typed;
        !typed.empty() && !ic_add_typed(typed.data(), static_cast<long>(typed.size()))) {
        repl->note("what you typed before the prompt was there is too long: type it again");
    }
    return repl;
}

Repl::~Repl() {
    ic_set_wake_handler(-1, nullptr, nullptr);
    ic_set_rows_handler(nullptr, nullptr);
    ic_set_paste_handler(nullptr, nullptr);
    ic_set_key_handler(nullptr, nullptr);
    ic_set_default_completer(nullptr, nullptr);
    g_repl_live.store(false);
}

void Repl::set_completions(CompletionSource source) {
    const std::scoped_lock lock{mutex_};
    source_ = std::move(source);
}

std::vector<Completion> Repl::completions_for(std::string_view before_cursor) const {
    const std::scoped_lock lock{mutex_};
    return complete(before_cursor, source_);
}

std::size_t Repl::on_draw(std::string_view input, std::size_t rows) {
    if (input != typed_ && !sent_) { // it is called for every redraw
        typed_ = input;
        handler_.typing(input);
        list_ = typing_ ? fitting(input) : CommandList{};
    }
    if (ending_ != input) {
        ending_.reset(); // `\` before Enter: a line break
    }
    const auto room = screen_.editor_draws(input, rows);
    if (!room) {
        const std::scoped_lock lock{mutex_};
        screen_error_ = room.error();
    }
    return room.value_or(rows);
}

CommandList Repl::fitting(std::string_view input) const {
    const std::scoped_lock lock{mutex_};
    return {input, source_.commands};
}

void Repl::on_drawn(std::size_t rows, Cell cursor) {
    auto r = screen_.editor_drew(rows, cursor);
    if (r) {
        r = screen_.set_list(list_);
    }
    if (r && ending_) {
        r = screen_.lend(); // it ends its row next
    }
    if (!r) {
        const std::scoped_lock lock{mutex_};
        screen_error_ = std::move(r.error());
    }
}

bool Repl::on_wake() {
    sent_ = handler_.sent();
    if (sent_) {
        ending_ = "";
    }
    return sent_.has_value();
}

void Repl::after_key(long key, KeyAction action, std::string_view input) {
    ending_.reset();
    if (action == KeyAction::enter || action == KeyAction::quit ||
        (action == KeyAction::pass && key == kEnter)) {
        ending_ = input;
    } else if (action == KeyAction::pass && input.empty() && (key == kCtrlG || key == kCtrlD)) {
        ending_ = "";
    }
}

const std::string& Repl::on_paste(std::string_view bytes, std::string_view input) {
    typing_ = false;
    pasted_ = clean_paste(bytes);
    if (!shows_whole(pasted_) || !screen_.fits_input(std::string{input} + pasted_)) {
        pasted_ = pastes_.keep(std::move(pasted_));
    }
    return pasted_;
}

std::vector<Pastes::Piece> Repl::remember(std::string_view line) {
    const auto text = as_pasted(line);
    ic_history_add(text.c_str());
    return pastes_.pieces(text);
}

// Behind the lines this process has, whose history is one, like the flag.
void Repl::add_earlier() {
    static std::once_flag once;
    std::call_once(once, [this] {
        for (const auto& pieces : handler_.earlier()) {
            std::string line;
            for (const auto& piece : pieces) {
                line += piece.pasted ? pastes_.keep(piece.text) : piece.text;
            }
            ic_history_add_older(line.c_str());
        }
    });
}

std::string Repl::as_pasted(std::string_view line) {
    auto text = clean_paste(line);
    if (shows_whole(text)) {
        return text;
    }
    // Behind a mark it would be a command no more: its name, the `!` or the agent stays in front.
    const auto input = [&] {
        const std::scoped_lock lock{mutex_};
        return classify(text, source_.agents, source_.commands);
    }();
    std::string head;
    switch (input.kind) {
    case Input::Kind::prompt:
        return pastes_.keep(std::move(text));
    case Input::Kind::command:
        head = "/" + input.name + " ";
        break;
    case Input::Kind::shell:
        head = "!";
        break;
    case Input::Kind::mention:
        head = "@" + input.name + " ";
        break;
    }
    return head + pastes_.keep(input.text);
}

void Repl::note(std::string_view text) {
    const std::vector<std::string> line{"  " + std::string{text}};
    if (auto r = screen_.print(line); !r) {
        const std::scoped_lock lock{mutex_};
        screen_error_ = std::move(r.error());
    }
}

// What a key does with the list under the prompt; nullopt: it is not for the list.
std::optional<Repl::KeyAction> Repl::on_list_key(long key, std::string_view input) {
    if (list_.empty()) {
        if (key == kTab) { // for a line that came whole it opens now
            list_ = fitting(input);
        }
        return list_.empty() ? std::nullopt : std::optional{KeyAction::handled};
    }
    if (!screen_.shows_list()) {
        return std::nullopt; // nobody sees what they would take
    }
    switch (key) {
    case kUp:
        list_.up();
        return KeyAction::handled;
    case kDown:
        list_.down();
        return KeyAction::handled;
    case kTab:
        replacement_ = list_.completed();
        return KeyAction::replace;
    case kEnter:
        if (list_.line() == input) {
            return std::nullopt; // typed in full
        }
        replacement_ = list_.needs_more() ? list_.completed() : list_.line();
        return list_.needs_more() ? KeyAction::replace : KeyAction::enter;
    default:
        return std::nullopt;
    }
}

Repl::KeyAction
Repl::on_key(long key, std::string_view input, std::chrono::steady_clock::time_point now) {
    const bool empty = trim(input).empty() && input.find('\n') == std::string_view::npos;
    if (const auto picks = picks_key(key); picks && input.empty() && handler_.pick(*picks)) {
        return KeyAction::handled;
    }
    if (key == kCtrlL) { // from the history search, too: typing_ stays as that set it
        // Not the editor's clear: it wipes the live area. The screen lays out what it shows again.
        if (auto r = screen_.relayout(); !r) {
            const std::scoped_lock lock{mutex_};
            screen_error_ = std::move(r.error());
        }
        return KeyAction::handled;
    }
    if (const auto done = on_list_key(key, input)) {
        typing_ = true;
        entered_ = *done == KeyAction::enter;
        return *done;
    }
    // What these put on the prompt comes whole, from the history or the queue.
    typing_ = key != kUp && key != kDown && key != kCtrlP && key != kCtrlN && key != kCtrlR;
    if (!typing_) {
        list_ = {};
    }
    switch (key) {
    case kEsc:
        if (!input.empty()) {
            return KeyAction::pass; // the editor clears the text
        }
        if (handler_.busy()) {
            handler_.interrupt();
        }
        return KeyAction::handled;
    case kCtrlC:
        if (!input.empty()) {
            return KeyAction::pass; // as Esc does
        }
        if (quit_armed_ && now - *quit_armed_ <= options_.quit_window) {
            return KeyAction::quit;
        }
        quit_armed_ = now;
        if (handler_.busy()) {
            handler_.interrupt();
        }
        note("Ctrl-C again to quit");
        return KeyAction::handled;
    case kEnter:
        return empty ? KeyAction::handled : KeyAction::pass;
    case kUp:
        if (input.empty()) {
            if (auto back = handler_.recall()) {
                replacement_ = std::move(*back);
                return KeyAction::replace;
            }
        }
        [[fallthrough]]; // the editor moves in the text, then walks the history
    case kCtrlP:
    case kCtrlR:
        add_earlier();
        return KeyAction::pass;
    case kCtrlO:
        handler_.key(ReplKey::expand_tool);
        return KeyAction::handled;
    case kCtrlT:
        handler_.key(ReplKey::agent_table);
        return KeyAction::handled;
    case kCtrlS:
        handler_.key(ReplKey::pulse);
        return KeyAction::handled;
    case kF1:
        return KeyAction::handled; // the editor's help scrolls in rows the screen does not know
    default:
        return KeyAction::pass;
    }
}

std::expected<void, Error> Repl::run() {
    const auto style = Style{.color = options_.color};
    while (true) {
        // A new prompt starts empty, and no redraw says so before a key: the last line is gone.
        // Not so after a line that was sent: the draft stands there again.
        if (!std::exchange(sent_, std::nullopt) && !typed_.empty()) {
            typed_.clear();
            handler_.typing("");
        }
        if (auto r = screen_.begin_input(); !r) {
            return r;
        }
        if (auto r = screen_.lend(); !r) { // it writes its prompt
            return r;
        }
        std::optional<EditorMode> mode;
        if (editing_) {
            mode.emplace();
        }
        char* raw = ic_readline("");
        mode.reset();
        ending_.reset();
        // Without its editor isocline has no text for an empty line either.
        const bool entered = std::exchange(entered_, false);
        const bool closed = !entered && !sent_ && raw == nullptr &&
                            (editing_ || std::feof(stdin) != 0 || std::ferror(stdin) != 0);
        const std::string line = entered ? replacement_
                                 : sent_ ? as_pasted(*sent_)
                                         : (raw == nullptr ? "" : raw);
        ic_free(raw);
        if ((entered || sent_) && !trim(line).empty()) {
            ic_history_add(line.c_str()); // the editor did not see it whole, or at all
        }
        if (!sent_) {
            list_ = {};
        }
        if (auto r = screen_.end_input(); !r) {
            return r;
        }
        {
            const std::scoped_lock lock{mutex_};
            if (screen_error_) {
                return std::unexpected(*screen_error_);
            }
        }
        if (closed) {
            return {}; // Ctrl-D on an empty prompt, Ctrl-C twice, or input closed
        }
        if (trim(line).empty()) {
            continue; // Ctrl-G on the empty prompt
        }
        quit_armed_.reset();
        // A paste shown as its mark is never a command, whatever it starts with.
        auto input = [&] {
            const std::scoped_lock lock{mutex_};
            return classify(line, source_.agents, source_.commands);
        }();
        // A shell runs the text itself; a model is told which of it was pasted.
        input.text = input.kind == Input::Kind::shell ? pastes_.expand(input.text)
                                                      : pastes_.expand_marked(input.text);
        input.typed = trim(line);
        input.pieces = pastes_.pieces(line); // as the editor's history has it, indentation too
        input.sent = sent_.has_value();
        if (input.kind == Input::Kind::command && input.name == "exit") {
            return {};
        }
        if (auto r = screen_.print(asked_rows(line, style), Voice::asked); !r) {
            return r;
        }
        handler_.submit(std::move(input));
        if (handler_.leaving()) {
            return {};
        }
    }
}

} // namespace lol::ui
