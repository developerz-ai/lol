#include "lol/app/public_text.hpp"

#include "lol/agent/commands.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <optional>
#include <system_error>
#include <vector>

namespace lol::app {

namespace {

using namespace std::string_view_literals;

constexpr std::string_view kPrivate = "…";

constexpr std::array kShapes{
    "[fallback] {}: {e}"sv,
    "[search]: {e}"sv,
    "agents/mcp shutdown: {e}"sv,
    "asking again: {e}"sv,
    "asking on: {e}"sv,
    "auto staff: every role runs on main: {e}"sv,
    "auto staff: model scores cannot be read, so every role runs on main: {e}"sv,
    "auto staff: no model scores, so every role runs on main: {e}"sv,
    "auto staff: picked: plan {}, worker {}"sv,
    "auto staff: {} is out: {e}"sv,
    "auto staff: {} lists nothing: {e}"sv,
    "autocompact setting: {e}"sv,
    "bell: {e}"sv,
    "cannot lock {}: {e}"sv,
    "compacting after the plan: {e}"sv,
    "compacting after a merge: {e}"sv,
    "config read again: {n} providers"sv,
    "config: {e}"sv,
    "data copies: {e}"sv,
    "exit after {n} ms (tasks {n} ms, agents and mcp {n} ms)"sv,
    "exit: {n} process groups stopped, {n} tasks still running"sv,
    "forge tools off: gh auth token: {e}"sv,
    "forge tools: {e}"sv,
    "forge tools {w}"sv,
    "forgetting process group: {e}"sv,
    "gate baseline: {e}"sv,
    "gate check: baseline: {e}"sv,
    "gate check: git: {e}"sv,
    "gate check: git diff: {e}"sv,
    "git in {}: {e}"sv,
    "guard: {e}"sv,
    "heavy commands run without a slot: {e}"sv,
    "info/exclude: {e}"sv,
    "is the work proven and uncommitted: {e}"sv,
    "kv get {}: {e}"sv,
    "kv put {}: {e}"sv,
    "kv replace {}: {e}"sv,
    "listing {e}"sv,
    "log: {e}"sv,
    "LOL_LINK: {}: {e}: the run goes on, what cannot be written there is lost"sv,
    "maintenance {}: {}"sv,
    "maintenance: left to the newer lol: {e}"sv,
    "--max-cost reached: ${n}"sv,
    "--max-cost: listing {} failed: {e}"sv,
    "mcp: configuration reloaded"sv,
    "mcp: {e}"sv,
    "new hosts: git grep: {e}"sv,
    "new hosts: git: {e}"sv,
    "no process guard ({e}): a kill -9 leaves groups for the next start"sv,
    "not waiting for it: {}"sv,
    "once {}: {e}"sv,
    "parked: {}"sv,
    "plan status {}: new workers are not told all it learned: {e}"sv,
    "plan status {}: {e}"sv,
    "prices and limits of {}: {e}"sv,
    "process guard: {e}; a key command may outlive a Ctrl-C"sv,
    "project files changed: the system prompt is built again"sv,
    "provider {}: {e}"sv,
    "pulse: {e}"sv,
    "reap: group {n} ({}) survived SIGKILL"sv,
    "reap: the boot time cannot be read from /proc/stat: nothing is signalled"sv,
    "reaped group {n} left by pid {n}: {}"sv,
    "reaping leftovers: {e}"sv,
    "recording process group {n}: {e}"sv,
    "repl: a queued line the run did not read starts the next run"sv,
    "repl: interrupt"sv,
    "repl: leaving the session, stopping what is in flight"sv,
    "repl: run ended, exit {n} paused={w}"sv,
    "repl: run starts"sv,
    "repl: submit kind={n} name={w}"sv,
    "repl: {e}"sv,
    "resize: {e}"sv,
    "run failed ({e}); resuming it, {n} of {n}"sv,
    "run ended, exit {n}"sv,
    "saving messages: {e}"sv,
    "saving the run: {e}"sv,
    "scratchpad: {e}"sv,
    "screen close: {e}"sv,
    "screen: {e}"sv,
    "session model: {e}"sv,
    "session status: {e}"sv,
    "session title: {e}"sv,
    "the transcript of a resumed session: {e}"sv,
    "what a summary of {} replaced is not kept: {e}"sv,
    "what is set to Never Trust in the keychain is not seen: {e}"sv,
    "what the session used before: {e}"sv,
    "{e}: a summary leaves the system prompt as it was"sv,
    "code graph: {e}"sv,
    "staff: {e}"sv,
    "stale lock {}: {e}"sv,
    "typed lines: {e}"sv,
    "unused session: {e}"sv,
    "update check: {e}"sv,
    "update: {e}"sv,
    "usage record: {e}"sv,
    "the run's bill: {e}"sv,
    "waiting for {}: {e}"sv,
    "{} answers a tiny request: this one may be what it breaks on"sv,
    "{} answers no tiny request either: it is down"sv,
    "worktrees: cannot lock {}: {e}"sv,
    "worktrees: `git merge --abort` in {} failed"sv,
    "worktrees: {} is gone from the trash: {}"sv,
    "worktrees: {} is not where it was: kept"sv,
    "worktrees: {} stays: {}"sv,
    "worktrees: {} was left by a git that is gone: now {}"sv,
    "worktrees: {} was never finished: made anew"sv,
    "worktrees: the submodule {} was never finished: made anew"sv,
    "worktrees: {e}"sv,
    "{} not refreshed: {e}"sv,
    "{} left out of this call: {e}"sv,
    "{} refused its key, and no new one came: {e}"sv,
    "{} refused its key: going on with a new one from its command"sv,
    "{} stays open to other users: {e}"sv,
    "{n} log lines lost before the one above: {e}"sv,
    "{e}: the system prompt in use stays"sv,
    "auto staff: model scores cannot be read, so prices stand for strength: {e}"sv,
    "auto staff: no model scores, so prices stand for strength: {e}"sv,
    "session place: {e}"sv,
    "commits not pushed: git: {e}"sv,
    "commits of {} only here: git: {e}"sv,
    "commits of the run: git: {e}"sv,
    "search key {}: {e}"sv,
    "sessions held: {e}"sv,
    "a signal: stopping the run"sv,
    "a signal will not stop this run: {e}"sv,
    "the terminal's title: {e}"sv,
    "other lols here: {e}"sv,
    "worktree {}: {e}"sv,
    "{}: account not read: {e}"sv,
    "{w}: {e}"sv, // a background task; the last, as it takes any `a: b`
};

// What {w} may be, beside the names of lol's commands.
constexpr std::array kWords{"true"sv, "false"sv, "on"sv, "off"sv, "maintenance"sv};

// Beside the system's own (errno).
constexpr std::array kErrors{
    "--max-cost"sv,
    "--max-turns"sv,
    "GitHub API rate limit reached"sv,
    "HOME is not set"sv,
    "Host not found"sv,
    "TLS handshake"sv,
    "a prompt is already running"sv,
    "attempt to write a readonly database"sv,
    "bad URL"sv,
    "body is over"sv,
    "cancelled"sv,
    "cannot create"sv,
    "cannot open"sv,
    "cannot start a DNS lookup"sv,
    "certificate has expired"sv,
    "certificate verify failed"sv,
    "checksum mismatch"sv,
    "compaction failed"sv,
    "connect timed out"sv,
    "connection closed before the response"sv,
    "constraint failed"sv,
    "database disk image is malformed"sv,
    "database is locked"sv,
    "database or disk is full"sv,
    "disk I/O error"sv,
    "failed its smoke test"sv,
    "file is not a database"sv,
    "fuel reading failed"sv,
    "is not signed by the lol release key"sv,
    "lol was closed"sv,
    "lol.db cannot be written"sv,
    "lol.db is busy"sv,
    "lol.db is damaged"sv,
    "model list pagination did not advance"sv,
    "no addresses to connect to"sv,
    "no compact model configured"sv,
    "no model for this role"sv,
    "no such column"sv,
    "no such table"sv,
    "no target could be tried"sv,
    "posix_spawn file actions failed"sv,
    "request did not finish"sv,
    "self-signed certificate"sv,
    "stopped"sv,
    "stream ended before the model stopped"sv,
    "the key was refused"sv,
    "the model list is unavailable"sv,
    "the pulse reply is missing its done/now/next/ETA lines"sv,
    "the terminal closed its input"sv,
    "the terminal did not report the cursor"sv,
    "timed out"sv,
    "unable to get local issuer certificate"sv,
    "unable to open database file"sv,
};

constexpr std::array kTools{
    "ask"sv,       "bash"sv,
    "done_when"sv, "edit"sv,
    "glob"sv,      "grep"sv,
    "mcp"sv,       "mcp_call"sv,
    "pr"sv,        "mcp_describe_tools"sv,
    "pr_write"sv,  "mcp_fetch_result"sv,
    "read"sv,      "mcp_list_tools"sv,
    "send"sv,      "set_models"sv,
    "skill"sv,     "task"sv,
    "todo"sv,      "web"sv,
    "write"sv,     "batch"sv,
};

constexpr std::array kModelWords{
    "air"sv,       "awq"sv,       "beta"sv,      "chat"sv,         "chatgpt"sv,  "claude"sv,
    "code"sv,      "coder"sv,     "codestral"sv, "codex"sv,        "command"sv,  "deepseek"sv,
    "devstral"sv,  "ernie"sv,     "exp"sv,       "experimental"sv, "fable"sv,    "fast"sv,
    "flash"sv,     "fp"sv,        "free"sv,      "gemini"sv,       "gemma"sv,    "gguf"sv,
    "glm"sv,       "gpt"sv,       "gptq"sv,      "granite"sv,      "grok"sv,     "haiku"sv,
    "hermes"sv,    "high"sv,      "instant"sv,   "instruct"sv,     "int"sv,      "it"sv,
    "kimi"sv,      "large"sv,     "latest"sv,    "lite"sv,         "llama"sv,    "low"sv,
    "magistral"sv, "max"sv,       "maverick"sv,  "medium"sv,       "micro"sv,    "mini"sv,
    "minimax"sv,   "ministral"sv, "mistral"sv,   "mixtral"sv,      "moonshot"sv, "nano"sv,
    "nemotron"sv,  "nova"sv,      "omni"sv,      "opus"sv,         "oss"sv,      "phi"sv,
    "plus"sv,      "preview"sv,   "pro"sv,       "qwen"sv,         "qwq"sv,      "reasoner"sv,
    "reasoning"sv, "scout"sv,     "seed"sv,      "small"sv,        "sonnet"sv,   "step"sv,
    "think"sv,     "thinking"sv,  "turbo"sv,     "ultra"sv,        "vision"sv,   "vl"sv,
    "xl"sv,
};

constexpr std::array kDistros{
    "almalinux"sv, "alpine"sv,   "amzn"sv,   "arch"sv,          "cachyos"sv,
    "centos"sv,    "debian"sv,   "deepin"sv, "elementary"sv,    "endeavouros"sv,
    "fedora"sv,    "gentoo"sv,   "kali"sv,   "linuxmint"sv,     "macos"sv,
    "manjaro"sv,   "nixos"sv,    "ol"sv,     "opensuse-leap"sv, "opensuse-tumbleweed"sv,
    "pop"sv,       "raspbian"sv, "rhel"sv,   "rocky"sv,         "sles"sv,
    "ubuntu"sv,    "void"sv,     "wolfi"sv,  "zorin"sv,
};

bool digit(char c) {
    return c >= '0' && c <= '9';
}

bool word_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

// The errno texts of this libc, whose log it is.
const std::vector<std::string>& system_errors() {
    static const auto all = [] {
        std::vector<std::string> out;
        for (int i = 1; i < 134; ++i) {
            out.push_back(std::generic_category().message(i));
        }
        return out;
    }();
    return all;
}

// The status of a refusal at `at`: `HTTP 429`, or `: 429 ` as provider::describe() writes it.
std::string_view http_status(std::string_view text, std::size_t at) {
    constexpr auto kHttp = "HTTP "sv;
    const bool named = text.substr(at).starts_with(kHttp);
    if (!named && !text.substr(0, at).ends_with(": ")) {
        return {};
    }
    const auto rest = text.substr(at + (named ? kHttp.size() : 0));
    const auto code = rest.substr(0, 3);
    const bool status = code.size() == 3 && (code[0] == '4' || code[0] == '5') &&
                        std::ranges::all_of(code, digit) &&
                        (rest.size() == 3 || !word_char(rest[3]));
    return status ? code : std::string_view{};
}

// The longest known error text that starts at `at`.
std::string_view known_error(std::string_view text, std::size_t at) {
    const auto rest = text.substr(at);
    std::string_view best;
    const auto look = [&](std::string_view phrase) {
        if (phrase.size() > best.size() && rest.starts_with(phrase) &&
            (phrase.size() == rest.size() || !word_char(rest[phrase.size()]))) {
            best = phrase;
        }
    };
    std::ranges::for_each(kErrors, look);
    std::ranges::for_each(system_errors(), look);
    return best;
}

bool known_word(std::string_view word) {
    return std::ranges::contains(kWords, word) ||
           std::ranges::contains(agent::kHousekeeping, word) ||
           std::ranges::contains(agent::kRunCommands, word);
}

bool number(std::string_view text) {
    return !text.empty() && text.size() <= 20 &&
           std::ranges::all_of(text, [](char c) { return digit(c) || c == '.' || c == '-'; });
}

std::string filled_in(char kind, std::string_view value) {
    switch (kind) {
    case 'n':
        return std::string{number(value) ? value : kPrivate};
    case 'w':
        return std::string{value.empty() || known_word(value) ? value : kPrivate};
    case 'e':
        return public_error(value);
    default:
        return std::string{kPrivate};
    }
}

// `message` as `shape` shows it; nullopt when it has another shape.
std::optional<std::string> matched(std::string_view shape, std::string_view message) {
    std::string out;
    for (;;) {
        const auto open = shape.find('{');
        const auto literal = shape.substr(0, open);
        if (!message.starts_with(literal)) {
            return std::nullopt;
        }
        out += literal;
        message.remove_prefix(literal.size());
        if (open == std::string_view::npos) {
            return message.empty() ? std::optional{out} : std::nullopt;
        }
        const auto close = shape.find('}', open);
        const char kind = close == open + 2 ? shape[open + 1] : '\0';
        shape.remove_prefix(close + 1);
        // Up to the text that follows it, or to the end.
        const auto next = shape.substr(0, shape.find('{'));
        const auto end = next.empty() ? message.size() : message.find(next);
        if (end == std::string_view::npos) {
            return std::nullopt;
        }
        out += filled_in(kind, message.substr(0, end));
        message.remove_prefix(end);
    }
}

// 20YYMMDD with a month and a day that exist.
bool is_date(std::string_view digits) {
    const auto two = [&digits](std::size_t at) {
        return ((digits[at] - '0') * 10) + (digits[at + 1] - '0');
    };
    return digits.starts_with("20") && two(4) >= 1 && two(4) <= 12 && two(6) >= 1 && two(6) <= 31;
}

// `opus`, `5`, `4o`, `llama3`, `8b`, `k3`, `20260101`.
bool model_word(std::string_view word) {
    std::string lower{word};
    std::ranges::transform(
        lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const auto digits = std::min(lower.find_first_of("0123456789"), lower.size());
    const auto stem = std::string_view{lower}.substr(0, digits);
    auto rest = std::string_view{lower}.substr(digits);
    if (stem.size() > 1 && !std::ranges::contains(kModelWords, stem)) {
        return false;
    }
    if (rest.empty()) {
        return stem.size() > 1;
    }
    const auto run = std::min(rest.find_first_not_of("0123456789"), rest.size());
    // A version or a date (`20241022`); a longer number may be an account's.
    if (run > 4 && !(run == 8 && is_date(rest.substr(0, 8)))) {
        return false;
    }
    rest.remove_prefix(run);
    return rest.empty() || (rest.size() == 1 && rest.front() >= 'a' && rest.front() <= 'z');
}

// The value of KEY in an os-release file, without its quotes.
std::string_view os_value(std::string_view text, std::string_view key) {
    while (!text.empty()) {
        auto line = text.substr(0, text.find('\n'));
        text.remove_prefix(std::min(line.size() + 1, text.size()));
        if (line.starts_with(key) && line.substr(key.size()).starts_with('=')) {
            line.remove_prefix(key.size() + 1);
            if (line.size() >= 2 && (line.front() == '"' || line.front() == '\'')) {
                line = line.substr(1, line.size() - 2);
            }
            return line;
        }
    }
    return {};
}

} // namespace

std::string public_error(std::string_view text) {
    constexpr std::size_t kRead = 4096; // a command's whole output can be in it
    constexpr std::size_t kMost = 5;
    text = text.substr(0, kRead);
    std::string out;
    bool hidden = false; // something private since the last thing shown
    const auto show = [&](std::string_view part) {
        if (hidden) {
            out += out.empty() ? "… " : " … ";
        } else if (!out.empty()) {
            out += ": ";
        }
        out += part;
        hidden = false;
    };
    std::size_t shown = 0;
    for (std::size_t i = 0; i < text.size() && shown < kMost;) {
        if (i == 0 || !word_char(text[i - 1])) {
            if (const auto code = http_status(text, i); !code.empty()) {
                show(std::format("HTTP {}", code));
                ++shown;
                i = text.find(code, i) + code.size();
                continue;
            }
            if (const auto phrase = known_error(text, i); !phrase.empty()) {
                show(phrase);
                ++shown;
                i += phrase.size();
                continue;
            }
        }
        hidden = hidden || !" :,;().\n\t"sv.contains(text[i]);
        ++i;
    }
    if (out.empty()) {
        return std::string{kPrivate};
    }
    return out + (hidden ? " …" : "");
}

std::string public_log_message(std::string_view message) {
    for (const auto shape : kShapes) {
        if (auto shown = matched(shape, message)) {
            return std::move(*shown);
        }
    }
    return public_error(message);
}

std::string public_log_line(std::string_view line) {
    // "2026-12-16T08:01:46.123 4242 info repl: run starts", as app/log.cpp writes it.
    constexpr std::string_view kTime = "0000-00-00T00:00:00.000 ";
    if (line.size() < kTime.size()) {
        return {};
    }
    for (std::size_t i = 0; i < kTime.size(); ++i) {
        if (kTime[i] == '0' ? !digit(line[i]) : line[i] != kTime[i]) {
            return {};
        }
    }
    auto rest = line.substr(kTime.size());
    const auto pid = rest.substr(0, rest.find(' '));
    if (pid.empty() || pid.size() > 10 || !std::ranges::all_of(pid, digit)) {
        return {};
    }
    rest.remove_prefix(pid.size());
    for (const auto level : {" info "sv, " warn "sv}) {
        if (rest.starts_with(level)) {
            return std::format("{}{}{}{}",
                               line.substr(0, kTime.size()),
                               pid,
                               level,
                               public_log_message(rest.substr(level.size())));
        }
    }
    return {};
}

std::string public_model(std::string_view ref) {
    constexpr auto kBetween = "-_.:@"sv;
    auto id = ref.substr(ref.rfind('/') + 1); // npos + 1 = 0: no slash
    std::string out;
    while (!id.empty()) {
        const auto word = id.substr(0, id.find_first_of(kBetween));
        out += word.empty() || model_word(word) ? word : kPrivate;
        id.remove_prefix(word.size());
        if (!id.empty()) {
            out += id.front();
            id.remove_prefix(1);
        }
    }
    return out.empty() ? "none" : out;
}

std::string public_tool(std::string_view name) {
    return std::string{std::ranges::contains(kTools, name) ? name : kPrivate};
}

std::string public_version(std::string_view version) {
    const auto end = std::min(version.find_first_not_of("0123456789."), version.size());
    auto out = version.substr(0, std::min<std::size_t>(end, 20));
    while (out.ends_with('.')) {
        out.remove_suffix(1);
    }
    return out.empty() ? "unknown" : std::string{out};
}

std::string public_distro(std::string_view os_release) {
    const auto id = os_value(os_release, "ID");
    if (std::ranges::contains(kDistros, id)) {
        const auto version = os_value(os_release, "VERSION_ID");
        return version.empty() ? std::string{id}
                               : std::format("{} {}", id, public_version(version));
    }
    // A derived or a company's own one: what it is built on.
    auto like = os_value(os_release, "ID_LIKE");
    while (!like.empty()) {
        const auto base = like.substr(0, like.find(' '));
        if (std::ranges::contains(kDistros, base)) {
            return std::format("like {}", base);
        }
        like.remove_prefix(std::min(base.size() + 1, like.size()));
    }
    return "unknown";
}

std::string public_choice(std::string_view value, std::span<const std::string_view> known) {
    if (value.empty()) {
        return "unset";
    }
    return std::string{std::ranges::contains(known, value) ? value : "other"sv};
}

std::span<const std::string_view> log_shapes() {
    return kShapes;
}

} // namespace lol::app
