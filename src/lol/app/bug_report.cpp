#include "lol/app/bug_report.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/app/model_hub.hpp"
#include "lol/app/public_text.hpp"
#include "lol/app/redact.hpp"
#include "lol/config/config.hpp"
#include "lol/config/env_profile.hpp"
#include "lol/config/fd.hpp"
#include "lol/config/keys.hpp"
#include "lol/config/project.hpp"
#include "lol/os/process.hpp"
#include "lol/provider/endpoint.hpp"
#include "lol/provider/message.hpp"
#include "lol/provider/probe.hpp"
#include "lol/store/db.hpp"
#include "lol/store/kv.hpp"
#include "lol/store/paths.hpp"
#include "lol/store/session_lock.hpp"
#include "lol/ui/terminal.hpp"
#include "lol/ui/text.hpp"
#include "lol/version.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <boost/json/parse.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <expected>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <ranges>
#include <span>
#include <string_view>
#include <system_error>
#include <variant>

namespace lol::app {

namespace {

namespace fs = std::filesystem;
using namespace std::string_view_literals;

// The issue form, .github/ISSUE_TEMPLATE/bug.yml: its label, and its fields filled by their ids.
constexpr std::string_view kIssueForm =
    "https://github.com/developerz-ai/lol/issues/new?template=bug.yml";
constexpr std::size_t kLogLines = 200;
constexpr std::size_t kToolCalls = 50;
constexpr std::size_t kLinkText = 1500;      // of the user's text: GitHub refuses a URL over 8 KB
constexpr std::chrono::seconds kAskLimit{3}; // git, gh, and a key's `!command`
constexpr std::chrono::milliseconds kDbWait{1000};

std::string env(const char* name) {
    const char* value = std::getenv(name); // NOLINT(concurrency-mt-unsafe): lol never writes it
    return value == nullptr ? std::string{} : std::string{value};
}

std::tm local_time(std::time_t at) {
    std::tm t{};
    ::localtime_r(&at, &t);
    return t;
}

// At most the last `most` bytes of a file; empty when it cannot be read.
std::string tail_of(const fs::path& path, std::size_t most) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) { // a pipe would block
        return {};
    }
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    const auto size = static_cast<std::streamoff>(in.tellg());
    if (!in || size <= 0) {
        return {};
    }
    in.seekg(std::max<std::streamoff>(size - static_cast<std::streamoff>(most), 0));
    return {std::istreambuf_iterator<char>(in), {}};
}

// --- keys ---------------------------------------------------------------------------------------

// Every value in a config.toml that does not parse: a key may be any of them.
void add_values(std::vector<std::string>& secrets, std::string_view toml) {
    constexpr std::string_view kAround = " \t\r\"',";
    for (const auto line : ui::text::lines(toml)) {
        auto value = line.substr(std::min(line.find('=') + 1, line.size())); // no `=`: the line
        value.remove_prefix(std::min(value.find_first_not_of(kAround), value.size()));
        value = value.substr(0, value.find_last_not_of(kAround) + 1);
        if (!value.empty()) {
            secrets.emplace_back(value);
        }
        // `key = "…" # a note`
        if (const auto quote = value.find_first_of("\"'"); quote != std::string_view::npos) {
            secrets.emplace_back(value.substr(0, quote));
        }
    }
}

struct Setup {
    std::string config; // the state of config.toml
    std::vector<config::Provider> providers;
    int unread_keys = 0; // the variable is not set, or the command failed
    config::Scrubber scrubber{std::span<const std::string>{}};
};

Setup read_setup(const std::optional<store::Paths>& paths, const config::Scrubber* known) {
    Setup setup{.config = "none", .providers = {}};
    const auto lookup = config::process_env();
    config::Config parsed;
    std::vector<std::string> secrets;
    const auto file = paths ? paths->lol_dir() / "config.toml" : fs::path{};
    std::error_code ec;
    if (paths && fs::exists(file, ec)) {
        if (auto loaded = config::load(file)) {
            parsed = std::move(*loaded);
            setup.config = "ok";
        } else {
            setup.config =
                loaded.error().code == config::Code::io ? "cannot be read" : "does not parse";
            add_values(secrets, tail_of(file, std::size_t{1} << 20U));
        }
    }
    setup.providers = config::all_providers(parsed, lookup);
    // A running lol's own scrubber (`known`) has its `!command` keys: they are not run again. The
    // file's literal and `$VAR` keys are read either way, as they may have changed since.
    config::KeyResolver keys(lookup, config::shell_runner({}, kAskLimit));
    const auto resolve = [&](const std::string& spec) {
        if (spec.empty() || (known != nullptr && spec.starts_with('!'))) {
            return false;
        }
        return keys.resolve(spec).has_value();
    };
    for (const auto& p : setup.providers) {
        if (!resolve(p.key) && known == nullptr && !p.key.empty()) {
            ++setup.unread_keys;
        }
    }
    if (parsed.search && !resolve(parsed.search->brave) && known == nullptr &&
        !parsed.search->brave.empty()) {
        ++setup.unread_keys;
    }
    // A file that does not parse: any of its values may name a key. Its `!command`s are not run:
    // one may be commented out.
    for (const auto& value : std::vector<std::string>{secrets}) {
        if (value.starts_with('$')) {
            (void)resolve(value);
        }
    }
    std::ranges::move(keys.resolved_values(), std::back_inserter(secrets));
    setup.scrubber = config::Scrubber{secrets};
    return setup;
}

// --- system -------------------------------------------------------------------------------------

std::string tool_version(const std::string& tool, const CommandOwner& owner) {
    const std::vector<std::string> argv{tool, "--version"};
    const auto asked = run_command(argv, "/", kAskLimit, owner);
    if (!asked || asked->exit != 0) {
        return "not found";
    }
    const auto at = asked->out.find("version ");
    return at == std::string::npos ? "unknown"
                                   : public_version(std::string_view{asked->out}.substr(at + 8));
}

std::string libc() {
    const auto [name, version] = os::libc();
    return version.empty() ? name : std::format("{} {}", name, public_version(version));
}

struct System {
    std::string arch = "unknown";
    std::string distro;
    std::string kernel = "unknown";
};

System this_system() {
    System out;
    out.distro = public_distro(os::release());
    utsname name{};
    if (::uname(&name) == 0) {
        const std::string_view release{std::data(name.release)};
        constexpr std::array kArchs{"x86_64"sv, "aarch64"sv, "arm64"sv};
        out.arch = public_choice(std::data(name.machine), kArchs);
        out.kernel = public_version(release) + (release.contains("icrosoft") ? " (WSL)" : "");
    }
    return out;
}

std::string terminal() {
    constexpr std::array kTerms{"alacritty"sv,
                                "dumb"sv,
                                "foot"sv,
                                "linux"sv,
                                "rxvt-unicode-256color"sv,
                                "screen"sv,
                                "screen-256color"sv,
                                "tmux"sv,
                                "tmux-256color"sv,
                                "vt100"sv,
                                "wezterm"sv,
                                "xterm"sv,
                                "xterm-256color"sv,
                                "xterm-ghostty"sv,
                                "xterm-kitty"sv};
    constexpr std::array kPrograms{"Apple_Terminal"sv,
                                   "Hyper"sv,
                                   "WarpTerminal"sv,
                                   "WezTerm"sv,
                                   "ghostty"sv,
                                   "iTerm.app"sv,
                                   "tmux"sv,
                                   "vscode"sv,
                                   "zed"sv};
    auto out = std::format("TERM {} · program {}",
                           public_choice(env("TERM"), kTerms),
                           public_choice(env("TERM_PROGRAM"), kPrograms));
    if (const auto size = ui::terminal_size(STDOUT_FILENO)) {
        out += std::format(" · {}×{}", size->cols, size->rows);
    }
    return out;
}

// --- lol.db -------------------------------------------------------------------------------------

std::string db_problem(const store::Error& error) {
    switch (error.code) {
    case store::Code::busy:
        return "busy: another process holds it";
    case store::Code::corrupt:
        return "damaged";
    default:
        return "cannot be read: " + public_error(error.message);
    }
}

// The API format lol speaks to `ref`, from the probe that lol.db keeps.
std::string dialect_of(store::Db& db, const Setup& setup, std::string_view ref) {
    const auto parts = split_ref(ref);
    if (!parts) {
        return "unknown";
    }
    const auto provider =
        std::ranges::find(setup.providers, parts->provider, &config::Provider::name);
    if (provider == setup.providers.end()) {
        return "unknown";
    }
    const auto cached =
        store::kv::get(db, provider::probe_cache_key(provider->name, provider->url));
    // No probe yet, or not readable: no JSON either way.
    const auto probe = cached ? cached->value_or("") : std::string{};
    boost::system::error_code ec;
    const auto json = boost::json::parse(probe, ec);
    const auto* o = ec ? nullptr : json.if_object();
    if (o == nullptr) {
        return "unknown";
    }
    const auto speaks = [o](std::string_view format) {
        const auto* v = o->if_contains(format);
        return v != nullptr && v->is_bool() && v->get_bool();
    };
    return std::string{
        provider::to_string(provider::pick_dialect({.anthropic = speaks("anthropic"),
                                                    .openai_chat = speaks("openai_chat"),
                                                    .openai_responses = speaks("openai_responses")},
                                                   parts->model))};
}

bool had_run(const store::Session& s) {
    return s.message_count > 0 || !s.run_json.empty();
}

std::string ending(const store::Session& s, const fs::path& locks) {
    const std::string_view status = s.status;
    if (status == "done") {
        return "done (exit 0)";
    }
    if (status == "paused") {
        return "paused with Esc";
    }
    if (status == "active") {
        return store::SessionLock::held(locks, s.id) ? "still working"
                                                     : "cut off: that lol ended without saying so";
    }
    if (status.starts_with("stopped: --max-")) {
        return public_error(status) + " (exit 3)";
    }
    return public_error(status) + " (exit 1 or 2)";
}

// `bash  exit 2  140 ms`, `read  ok`.
std::string call_line(const provider::ToolCall& call, const provider::ToolResult* result) {
    const auto name = public_tool(call.name);
    if (result == nullptr) {
        return name + "  no result";
    }
    const auto exit = call.name == "bash" ? agent::bash_exit_code(result->content) : std::nullopt;
    if (!exit) {
        return name + (result->is_error ? "  error" : "  ok");
    }
    auto line = std::format("{}  exit {}", name, *exit);
    // "exit=2 (140 ms)", as tools::render_job() writes it.
    const std::string_view content = result->content;
    const auto head = content.substr(0, content.find('\n'));
    if (const auto at = head.find(" ("); at != std::string_view::npos) {
        const auto digits = head.substr(at + 2);
        std::int64_t ms = 0;
        const auto [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), ms);
        if (ec == std::errc{} && std::string_view{end, digits.data() + digits.size()} == " ms)") {
            line += std::format("  {} ms", ms);
        }
    }
    return line;
}

std::string run_section(store::Db& db, const store::Session& s, const fs::path& locks) {
    const auto t = local_time(std::chrono::system_clock::to_time_t(s.updated_at)); // as in the log
    auto out = std::format("- ended: {}\n- last active: {:04}-{:02}-{:02}T{:02}:{:02}:{:02}\n",
                           ending(s, locks),
                           t.tm_year + 1900,
                           t.tm_mon + 1,
                           t.tm_mday,
                           t.tm_hour,
                           t.tm_min,
                           t.tm_sec);
    const auto tokens = std::format("- tokens: {} in, {} out, {} cached, {} by subagents\n",
                                    s.tokens.in,
                                    s.tokens.out,
                                    s.tokens.cached,
                                    s.tokens_subs);
    const auto stored = store::messages::list(db, s.id);
    if (!stored) {
        return out + tokens + "- messages: " + db_problem(stored.error()) + "\n";
    }
    std::size_t turns = 0;
    std::size_t unreadable = 0;
    std::optional<provider::StopReason> stop;
    std::vector<provider::ToolCall> calls;
    std::map<std::string, provider::ToolResult, std::less<>> results;
    for (const auto& m : *stored) {
        auto message = provider::parse_message(m.content_json);
        if (!message) {
            ++unreadable;
            continue;
        }
        if (message->role == provider::Role::assistant) {
            ++turns;
            stop = message->stop;
        }
        for (auto& part : message->parts) {
            if (auto* call = std::get_if<provider::ToolCall>(&part)) {
                calls.push_back(std::move(*call));
            } else if (auto* result = std::get_if<provider::ToolResult>(&part)) {
                results.insert_or_assign(result->call_id, std::move(*result));
            }
        }
    }
    out += std::format("- turns: {}{}\n",
                       turns,
                       stop ? std::format(", the last one ended with {}", to_string(*stop)) : "");
    out += tokens;
    if (unreadable > 0) {
        out += std::format("- messages that cannot be read: {}\n", unreadable);
    }
    const auto shown = std::min(calls.size(), kToolCalls);
    out += std::format("- tool calls: {}", calls.size());
    if (shown == 0) {
        return out + "\n";
    }
    out += shown < calls.size() ? std::format(", the last {}:\n\n```\n", shown) : "\n\n```\n";
    for (const auto& call : std::span{calls}.last(shown)) {
        const auto result = results.find(call.id);
        out += call_line(call, result == results.end() ? nullptr : &result->second) + "\n";
    }
    return out + "```\n";
}

struct Stored {
    std::string state;  // of lol.db
    std::string models; // markdown list
    std::string runs;   // markdown sections
};

std::string model_list(const BugInput& input,
                       const store::Session* session,
                       const std::function<std::string(std::string_view)>& dialect) {
    auto models = input.models;
    if (models.empty() && session != nullptr) {
        models.emplace_back("main", session->model);
    }
    std::string out;
    for (const auto& [role, ref] : models) {
        out += std::format("- {}: {} ({})\n", role, public_model(ref), dialect(ref));
    }
    return out.empty() ? "- unknown\n" : out;
}

Stored read_db(const BugInput& input, const Setup& setup, const store::Paths& paths) {
    const auto no_dialect = [](std::string_view) { return std::string{"unknown"}; };
    std::error_code ec;
    if (!fs::exists(paths.db(), ec)) {
        return {.state = "none yet", .models = model_list(input, nullptr, no_dialect), .runs = {}};
    }
    auto db = store::Db::open_to_read(paths.db(), kDbWait);
    if (!db) {
        return {.state = db_problem(db.error()),
                .models = model_list(input, nullptr, no_dialect),
                .runs = {}};
    }
    const auto dialect = [&](std::string_view ref) { return dialect_of(*db, setup, ref); };
    const auto repo = config::repo_root(input.cwd);
    const auto scope = store::scope_of(input.cwd.string(), repo ? repo->string() : "");
    // The newest and the open runs rank first (store's retention order), so the first 4 hold all a
    // report names: no need to read the whole week.
    const auto recent = store::sessions::latest(*db, scope, store::kSessionsKept);
    if (!recent) {
        return {.state = db_problem(recent.error()),
                .models = model_list(input, nullptr, dialect),
                .runs = {}};
    }
    const auto find = [&](auto&& wanted) -> const store::Session* {
        const auto at = std::ranges::find_if(*recent, wanted);
        return at == recent->end() ? nullptr : &*at;
    };
    // The one open here, when it has done something; a lol that was just started again after a
    // crash has not.
    const auto* last = find([&](const auto& s) { return s.id == input.session && had_run(s); });
    if (last == nullptr) {
        last = find(had_run);
    }
    Stored out{.state = "ok", .models = model_list(input, last, dialect), .runs = {}};
    const auto locks = paths.locks();
    out.runs = "\n## The last session here (all its runs)\n\n" +
               (last == nullptr ? std::string{"none\n"} : run_section(*db, *last, locks));
    const auto* cut = find([&](const auto& s) {
        return (last == nullptr || s.id != last->id) && stopped_unexpectedly(s, locks);
    });
    if (cut != nullptr) {
        out.runs +=
            "\n## An earlier session whose run was cut off\n\n" + run_section(*db, *cut, locks);
    }
    return out;
}

// --- the log ------------------------------------------------------------------------------------

std::string log_section(const fs::path& logs) {
    constexpr std::size_t kRead = std::size_t{1} << 20U;
    std::vector<std::string> lines;
    for (const auto* name : {"lol.log", "lol.1.log"}) { // newest first
        std::vector<std::string> older;
        const auto text = tail_of(logs / name, kRead);
        for (const auto line : ui::text::lines(text)) {
            if (auto shown = public_log_line(line); !shown.empty()) {
                older.push_back(std::move(shown));
            }
        }
        older.insert(older.end(), lines.begin(), lines.end());
        lines = std::move(older);
        if (lines.size() >= kLogLines) {
            break;
        }
    }
    if (lines.empty()) {
        return "\n## lol's log\n\nempty or not readable\n";
    }
    const auto shown = std::span{lines}.last(std::min(lines.size(), kLogLines));
    std::string out;
    for (const auto& line : std::views::reverse(shown)) {
        if (line.contains(" warn ")) {
            out += "\n## The last error\n\n```\n" + line + "\n```\n";
            break;
        }
    }
    out += std::format("\n## lol's log\n\nThe last {} lines, of every lol on this machine. `…` is "
                       "something left out.\n\n```\n",
                       shown.size());
    for (const auto& line : shown) {
        out += line + "\n";
    }
    return out + "```\n";
}

// --- the user's words and the link
// ----------------------------------------------------------------

std::string url_encoded(std::string_view text) {
    std::string out;
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                           (c >= '0' && c <= '9') || "-_.~"sv.contains(c);
        out += plain ? std::string(1, c) : std::format("%{:02X}", byte);
    }
    return out;
}

std::string issue_link(std::string_view text, const System& system) {
    const auto title = text.empty() ? "lol bug report"sv : agent::first_line(text, 80);
    const auto said = agent::utf8_prefix(text, kLinkText);
    const auto what = std::format("{}{}", said, said.size() < text.size() ? " …" : "");
    const auto version = std::format("lol {} · {} · {}", kVersion, system.arch, system.distro);
    return std::format("{}&title={}&what={}&version={}",
                       kIssueForm,
                       url_encoded(title),
                       url_encoded(what),
                       url_encoded(version));
}

// --- the file
// -------------------------------------------------------------------------------------

// mkdir, for the user alone; an existing one is as good.
bool private_dir(const fs::path& dir) {
    return ::mkdir(dir.c_str(), 0700) == 0 || errno == EEXIST;
}

// The new file's path, or why there is none; a file cut short by a full disk is removed.
std::expected<fs::path, std::string> write_report(const store::Paths& paths,
                                                  std::string_view text) {
    const auto why = [] { return std::generic_category().message(errno); };
    const auto dir = paths.lol_dir() / "reports";
    if (!private_dir(paths.lol_dir()) || !private_dir(dir)) {
        return std::unexpected(why());
    }
    const auto t = local_time(std::time(nullptr));
    const auto stem = std::format("bug-{:04}{:02}{:02}-{:02}{:02}{:02}",
                                  t.tm_year + 1900,
                                  t.tm_mon + 1,
                                  t.tm_mday,
                                  t.tm_hour,
                                  t.tm_min,
                                  t.tm_sec);
    fs::path path;
    config::Fd fd;
    for (int n = 1; !fd && n < 100; ++n) { // two in one second
        path = dir / (n == 1 ? stem + ".md" : std::format("{}-{}.md", stem, n));
        fd = config::Fd{::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600)};
        if (!fd && errno != EEXIST) {
            break;
        }
    }
    if (!fd) {
        return std::unexpected(why());
    }
    while (!text.empty()) {
        const auto n = ::write(fd.get(), text.data(), text.size());
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            auto reason = why();
            (void)::unlink(path.c_str()); // half a report; the whole one is shown instead
            return std::unexpected(std::move(reason));
        }
        text.remove_prefix(static_cast<std::size_t>(n));
    }
    return path;
}

std::optional<store::Paths> lol_paths() {
    auto paths = store::Paths::from_env();
    return paths ? std::optional{std::move(*paths)} : std::nullopt;
}

} // namespace

std::string without_homes(std::string text, std::string_view home) {
    static constexpr auto kEnd = "/ \t\n\"'`:;,)"sv; // where a user name ends
    static constexpr auto kAfter = "/ \t\n\"'`:;,)."
                                   "!?]}>"sv; // what may follow a home: `in /srv/me.`
    const auto cut = [&text](std::string_view start, bool name_follows) {
        for (auto at = text.find(start); at != std::string::npos; at = text.find(start, at + 1)) {
            auto end = at + start.size();
            if (name_follows) {
                end = std::min(text.find_first_of(kEnd, end), text.size());
            }
            if (end == text.size() || kAfter.contains(text[end])) {
                text.replace(at, end - at, "~");
            }
        }
    };
    if (home.size() > 1) {
        cut(home, false);
    }
    cut("/home/", true);
    cut("/Users/", true);
    return text;
}

bool stopped_unexpectedly(const store::Session& session, const fs::path& locks_dir) {
    return session.status == "active" && !session.run_json.empty() &&
           !store::SessionLock::held(locks_dir, session.id);
}

BugReport make_bug_report(const BugInput& input) {
    const auto paths = lol_paths();
    const auto setup = read_setup(paths, input.scrubber);
    // As it is and without its escape codes, before a tab or a return becomes something else: each
    // may stand in a key.
    const auto clean = [&setup, &input](std::string_view text) {
        const auto out = scrub_text(setup.scrubber, text);
        return ui::text::sanitize(input.scrubber == nullptr ? out
                                                            : scrub_text(*input.scrubber, out));
    };
    const auto text = without_homes(clean(input.text), paths ? paths->home.string() : "");
    const auto system = this_system();
    const auto stored =
        paths ? read_db(input, setup, *paths)
              : Stored{.state = "no HOME, so no ~/.lol", .models = "- unknown\n", .runs = {}};

    BugReport report;
    report.link = issue_link(text, system);
    const auto body = std::format(
        "{}\n\n"
        "## System\n\n"
        "- lol {} ({})\n"
        "- {} · kernel {} · {}\n"
        "- terminal: {}\n"
        "- git {} · gh {}\n"
        "- config.toml: {} · providers: {}{}\n"
        "- lol.db: {}\n"
        "\n## Models\n\n{}{}{}",
        text.empty() ? "(no description)"sv : std::string_view{text},
        kVersion,
        libc(),
        system.distro,
        system.kernel,
        system.arch,
        terminal(),
        tool_version("git", input.owner),
        tool_version("gh", input.owner),
        setup.config,
        setup.providers.size(),
        setup.unread_keys == 0 ? ""
                               : std::format(" · keys that cannot be read: {}", setup.unread_keys),
        stored.state,
        stored.models,
        stored.runs,
        paths ? log_section(paths->logs()) : std::string{});
    // The link is not scrubbed again: its parts are, and a cut inside it would break it.
    report.markdown = std::format("# lol bug report\n\nLook through this file, then attach it to a "
                                  "new issue. Issues are public.\n{}\n\n## What went wrong\n\n{}",
                                  report.link,
                                  clean(body));
    return report;
}

std::vector<std::string> file_bug_report(const BugInput& input) {
    const auto report = make_bug_report(input);
    const auto paths = lol_paths();
    const auto file =
        paths
            ? write_report(*paths, report.markdown)
            : std::expected<fs::path, std::string>{std::unexpected(std::string{"HOME is not set"})};
    std::vector<std::string> lines;
    if (!file) {
        for (const auto line : ui::text::lines(report.markdown)) {
            lines.emplace_back(line);
        }
        lines.emplace_back();
        lines.push_back(
            std::format("the report could not be saved ({}): copy it from here", file.error()));
    } else {
        lines.push_back("report: " + file->string());
    }
    lines.emplace_back("It holds versions, the shape of the last run and lol's own log, without "
                       "prompts, code, commands or names. Look through it first: issues are "
                       "public.");
    if (input.narrow && file) { // the form alone fits a row; the file starts with the full link
        lines.push_back(std::format("new issue: {}", kIssueForm));
        lines.emplace_back("(the link at the top of the file has your text filled in)");
    } else {
        lines.push_back("new issue: " + report.link);
    }
    lines.emplace_back(file ? "Attach the file there and submit. lol sends nothing itself."
                            : "Paste the report there and submit. lol sends nothing itself.");
    return lines;
}

} // namespace lol::app
