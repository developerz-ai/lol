#include "lol/tools/git_stop.hpp"

#include "lol/guards/guards.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/tasks.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/cancel_after.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace lol::tools {

namespace asio = boost::asio;

namespace {

constexpr std::chrono::milliseconds kGitDeadline{30'000}; // a probe: answers at once or never
constexpr std::chrono::milliseconds kGitSilence{120'000}; // a diff of any size, as git writes on
constexpr std::size_t kMostRead = 1UZ << 20U;             // of a message, or a list of commits

// Of a shell that asks, in its directory: where it stands and the words, each ended by a NUL.
constexpr const char* kAskFile = "ask";
constexpr const char* kInputFile = "in"; // what `git commit -F -` was fed
constexpr const char* kGoFifo = "go";    // the answer

std::string error_of(int err) {
    return std::generic_category().message(err);
}

std::string quoted(const std::filesystem::path& path) {
    std::string out = "'";
    for (const char c : path.string()) {
        out += c == '\'' ? std::string("'\\''") : std::string(1, c);
    }
    return out + "'";
}

std::vector<std::string> split(std::string_view text, char end) {
    std::vector<std::string> parts;
    while (!text.empty()) {
        const auto part = text.substr(0, text.find(end));
        parts.emplace_back(part);
        text.remove_prefix(std::min(part.size() + 1, text.size()));
    }
    return parts;
}

// `git -C sub` with more words behind it.
std::vector<std::string> git_with(const guards::GitAsk& ask, std::vector<std::string> args) {
    auto argv = ask.git;
    std::ranges::move(args, std::back_inserter(argv));
    return argv;
}

// How a diff is printed for the scan: added lines are all it reads.
constexpr std::array<const char*, 5> kPlainDiff{
    "--no-color", "--no-ext-diff", "--no-textconv", "--no-relative", "-U0"};

std::string message_refused(std::string_view why) {
    return std::format("not committed: the commit message is public text, and {}", why);
}

} // namespace

std::expected<std::shared_ptr<GitStop>, std::string>
GitStop::open(const asio::any_io_executor& executor, Spec spec) {
    std::error_code ec;
    std::filesystem::create_directories(spec.dir, ec);
    auto name = (spec.dir / "git-XXXXXX").string();
    if (ec || ::mkdtemp(name.data()) == nullptr) {
        return std::unexpected(
            std::format("{}: {}", spec.dir.string(), ec ? ec.message() : error_of(errno)));
    }
    // From here on the object owns the directory.
    auto made = std::shared_ptr<GitStop>(new GitStop(executor, std::move(spec), name));
    const auto fifo = made->dir_ / kAskFile;
    if (::mkfifo(fifo.c_str(), 0600) != 0) {
        return std::unexpected(std::format("{}: {}", fifo.string(), error_of(errno)));
    }
    const int in = ::open(fifo.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (in < 0) {
        return std::unexpected(std::format("{}: {}", fifo.string(), error_of(errno)));
    }
    made->asked_.assign(in);
    made->writer_ = UniqueFd(::open(fifo.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC));
    if (!made->writer_) {
        return std::unexpected(std::format("{}: {}", fifo.string(), error_of(errno)));
    }
    return made;
}

GitStop::GitStop(const asio::any_io_executor& executor, Spec spec, std::filesystem::path dir)
    : spec_(std::move(spec))
    , dir_(std::move(dir))
    , strand_(asio::make_strand(executor))
    , asked_(strand_) {
}

GitStop::~GitStop() {
    std::error_code gone;
    std::filesystem::remove_all(dir_, gone);
}

std::string GitStop::prelude(const guards::GitStops& stops) const {
    // `__lol_was` runs the words as the line meant them: a function of the user's that had the name
    // before, else the program, by its path: `command git`, in Bash 3.2, forgets that a condition
    // mutes `set -e`, and so does `builtin` in any.
    //
    // `__lol_run` asks. FIFOs are opened to read and write, so that no open waits for the other
    // side; a lol that is gone took the directory along, or the wait ends by itself. USR1 ends the
    // line's own shell also from a pipe, a subshell or `bash -c`; its EXIT trap still runs.
    // Its own names all start with `__lol_`: a `local` hides the user's exported variable of that
    // name from the program that runs below it, and fails on a readonly one.
    constexpr std::string_view kFunctions =
        R"(__lol_sh=$$; trap 'exit 1' USR1; )"
        R"(__lol_was() {{ if declare -F "__lol_was_$1" >/dev/null; then "__lol_was_$@"; return; fi; )"
        R"(local __lol_at; __lol_at=$(type -P "$1") || __lol_at=; )"
        R"(if [ -z "$__lol_at" ] || declare -F "$__lol_at" >/dev/null; then command "$@"; )"
        R"(else shift; "$__lol_at" "$@"; fi; }}; )"
        R"(__lol_run() {{ local __lol_a= __lol_d=; )"
        R"(for __lol_a; do case $__lol_a in commit|push) break;; esac; __lol_a=; done; )"
        R"(if [ -n "$__lol_a" ]; then __lol_a=; )"
        R"(if __lol_d=$(mktemp -d {0}/XXXXXX) && mkfifo "$__lol_d/go" && )"
        R"(printf '%s\0' "$PWD" "${{GIT_DIR-}}" )"
        R"("${{GIT_WORK_TREE-}}" "${{GIT_INDEX_FILE-}}" "$@" >"$__lol_d/ask"; then )"
        R"({{ echo "${{__lol_d##*/}}" >&8 && IFS= read -r -t {1} __lol_a <&9 || __lol_a=; )"
        R"(if [ "$__lol_a" = input ]; then cat >"$__lol_d/in" && echo "${{__lol_d##*/}}" >&8 && )"
        R"(IFS= read -r -t {1} __lol_a <&9 || __lol_a=; fi; }} 8<>{0}/ask 9<>"$__lol_d/go"; fi; )"
        R"(if [ "$__lol_a" != go ]; then )"
        R"([ -n "$__lol_a" ] || echo "stopped before $1: lol did not answer" >&2; )"
        R"(kill -USR1 "$__lol_sh"; exit 1; fi; )"
        R"(if [ -f "$__lol_d/in" ]; then __lol_was "$@" <"$__lol_d/in"; return; fi; fi; )"
        R"(__lol_was "$@"; }}; )";
    // Longer than lol takes to say that it gave up itself.
    const auto patience = std::chrono::ceil<std::chrono::seconds>(spec_.longest).count() + 30;
    const auto here = quoted(dir_);
    std::string out = std::vformat(kFunctions, std::make_format_args(here, patience));
    const std::string_view exported = stops.in_shells ? "export -f __lol_was_{0}; " : "";
    std::string names;
    for (const auto& program : stops.programs) {
        out += std::format("if declare -F {0} >/dev/null; then "
                           "eval \"__lol_was_$(declare -f {0})\"; {1}fi; "
                           "{0}() {{ __lol_run {0} \"$@\"; }}; ",
                           program,
                           std::vformat(exported, std::make_format_args(program)));
        names += " " + program;
    }
    if (stops.in_shells) {
        out += std::format("export __lol_sh; export -f __lol_run __lol_was{}; ", names);
    }
    return out;
}

const config::Scrubber* GitStop::known() const {
    return spec_.scrubber ? spec_.scrubber() : nullptr;
}

std::string GitStop::refusal() const {
    const std::scoped_lock lock(mutex_);
    return refusal_.empty() && asking_
               ? "stopped before git ran: the call ended while lol still read what git takes, to "
                 "check it for secrets."
               : refusal_;
}

void GitStop::remind(std::shared_ptr<Reminders> notify, std::string task) {
    const std::scoped_lock lock(mutex_);
    if (!refusal_.empty()) {
        notify->push(std::format("task {}: {}", task, refusal_));
        return;
    }
    notify_ = std::move(notify);
    task_ = std::move(task);
}

void GitStop::refuse(std::string why) {
    why += "\nThe call stopped there: what stands before it on the line ran, nothing after it did.";
    const std::scoped_lock lock(mutex_);
    if (notify_) {
        notify_->push(std::format("task {}: {}", task_, why));
    }
    refusal_ = std::move(why);
}

void GitStop::serve(Job& job) {
    asio::co_spawn(
        strand_,
        [](std::shared_ptr<GitStop> self) -> asio::awaitable<void> {
            co_await self->listen();
        }(shared_from_this()),
        // Whatever ended it, a shell that asks gets no answer, which is a stop.
        asio::bind_cancellation_slot(stop_.slot(), [](const std::exception_ptr&) {}));
    // The coroutine holds this object until close(); a background job lives as long as the session.
    job.on_settled([stop = weak_from_this()](const Job&) {
        if (const auto self = stop.lock()) {
            self->close();
        }
    });
}

void GitStop::close() {
    asio::post(strand_, [self = shared_from_this()] {
        self->stop_.emit(asio::cancellation_type::terminal);
        boost::system::error_code gone;
        self->asked_.close(gone);
    });
}

asio::awaitable<void> GitStop::listen() {
    std::string asked;
    for (;;) {
        const auto [ec, n] = co_await asio::async_read_until(
            asked_, asio::dynamic_buffer(asked, 4096), '\n', asio::as_tuple(asio::use_awaitable));
        if (ec) {
            co_return;
        }
        const auto at = dir_ / std::filesystem::path(asked.substr(0, n - 1)).filename();
        asked.erase(0, n);
        asking(true);
        // One that takes too long is answered with a stop.
        auto [failed, said] = co_await asio::co_spawn(
            strand_,
            answer(at),
            asio::cancel_after(spec_.longest, asio::as_tuple(asio::use_awaitable)));
        const auto state = co_await asio::this_coro::cancellation_state;
        if (state.cancelled() != asio::cancellation_type::none) {
            co_return; // nobody waits for it any more
        }
        if (failed) {
            said = {.word = "stop",
                    .why = std::format("stopped before git ran: lol could not read what it takes "
                                       "within {} s, to check it for secrets.",
                                       spec_.longest.count() / 1000)};
        }
        if (said.word == "stop") {
            refuse(std::move(said.why));
        }
        asking(false);
        said.word += '\n';
        // The shell holds it open, so this never waits. One that is gone reads nothing.
        const UniqueFd go(::open((at / kGoFifo).c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC));
        [[maybe_unused]] const auto told =
            go ? ::write(go.get(), said.word.data(), said.word.size()) : 0;
    }
}

void GitStop::asking(bool now) {
    const std::scoped_lock lock(mutex_);
    asking_ = now;
}

asio::awaitable<GitStop::Answer> GitStop::answer(std::filesystem::path at) {
    const Answer go{.word = "go", .why = {}};
    const Answer input{.word = "input", .why = {}};
    const auto stop = [](std::string why) { return Answer{.word = "stop", .why = std::move(why)}; };
    std::ifstream file(at / kAskFile, std::ios::binary);
    const std::string text(std::istreambuf_iterator<char>(file), {});
    auto words = split(text, '\0');
    constexpr std::array<std::string_view, 3> kNames{"GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE"};
    if (words.size() <= kNames.size() + 1) {
        co_return stop("stopped before git ran: lol could not read what the shell asked.");
    }
    const std::filesystem::path cwd(words.front());
    auto env = spec_.env;
    for (std::size_t k = 0; k < kNames.size(); ++k) {
        std::erase_if(env, [&](const std::string& e) {
            return e.starts_with(kNames.at(k)) && e.substr(kNames.at(k).size()).starts_with('=');
        });
        if (!words[k + 1].empty()) {
            env.push_back(std::format("{}={}", kNames.at(k), words[k + 1]));
        }
    }
    env.emplace_back("LC_ALL=C");
    env.emplace_back("GIT_OPTIONAL_LOCKS=0");
    words.erase(words.begin(), words.begin() + kNames.size() + 1);
    const auto ask = guards::read_git(words, cwd);
    if (ask.git.empty()) {
        co_return go; // `git log commit`
    }
    // Outside a repository git says so itself, and does nothing.
    // (each argv named first: GCC 16 crashes on a braced list inside a co_await's call)
    auto where = git_with(ask, {"rev-parse", "--git-dir"});
    auto inside = co_await ask_git(std::move(where), cwd, env, 4096);
    if (!inside) {
        co_return stop(
            std::format("stopped before git ran: lol could not ask git what it takes, to "
                        "check it for secrets ({}).",
                        inside.error()));
    }
    if (inside->exit_code != 0) {
        co_return go;
    }
    if (ask.scope == guards::CommitScope::none) {
        auto why = co_await read_push(ask, cwd, env);
        co_return why.empty() ? go : stop(std::move(why));
    }
    std::string message = ask.message;
    auto files = ask.files;
    if (ask.reads_input) {
        std::error_code ec;
        if (!std::filesystem::exists(at / kInputFile, ec)) {
            co_return input;
        }
        files.push_back(at / kInputFile);
    }
    for (const auto& name : files) {
        std::error_code ec; // `-F <(…)` is a pipe of the shell's that can be read once
        const auto said = std::filesystem::is_regular_file(name, ec)
                              ? read_file(name, kMostRead)
                              : std::unexpected(name.string() + " is no file");
        if (!said) {
            co_return stop(message_refused(
                std::format("lol cannot read it ({}). Pass it as `git commit -F -` or in a file.",
                            said.error())));
        }
        message.append(*said).push_back('\n');
    }
    auto why = co_await read_commit(ask, cwd, env, std::move(message));
    co_return why.empty() ? go : stop(std::move(why));
}

asio::awaitable<std::expected<CommandOutput, std::string>>
GitStop::ask_git(std::vector<std::string> argv,
                 const std::filesystem::path& cwd,
                 const std::vector<std::string>& env,
                 std::size_t most) {
    SpawnSpec spec{.argv = std::move(argv), .cwd = cwd, .env = env, .hooks = spec_.hooks};
    co_return co_await run_command(std::move(spec), most, kGitDeadline);
}

// A git command's diff streamed through the secret scanner: no size limit, only the silence window
// (a git that stops writing is stuck). Unexpected when it cannot be read whole.
asio::awaitable<std::expected<std::vector<guards::SecretHit>, std::string>>
GitStop::scan(std::vector<std::string> argv,
              const std::filesystem::path& cwd,
              const std::vector<std::string>& env) {
    SpawnSpec spec{.argv = std::move(argv), .cwd = cwd, .env = env, .hooks = spec_.hooks};
    guards::SecretScanner scanner(known());
    auto diff = co_await stream_command(
        std::move(spec),
        [&scanner](std::string_view chunk) { // the stream ends before this frame does
            scanner.feed(chunk);
            return true;
        },
        kGitSilence);
    if (!diff) {
        co_return std::unexpected(diff.error());
    }
    if (diff->exit_code != 0) {
        co_return std::unexpected(std::format("git exit {}: {}", diff->exit_code, diff->err));
    }
    co_return std::move(scanner).finish();
}

// Why a commit must not be made; empty: it may.
asio::awaitable<std::string> GitStop::read_commit(const guards::GitAsk& ask,
                                                  const std::filesystem::path& cwd,
                                                  const std::vector<std::string>& env,
                                                  std::string message) {
    if (const auto bad = guards::scan_public_text(message, known())) {
        co_return message_refused(*bad);
    }
    // The index against HEAD (an unborn branch: against nothing); for -a, --include, --only and
    // pathspecs also the working tree against the index: together, everything that differs from
    // HEAD in either, a superset of what is committed.
    std::vector<std::vector<std::string>> diffs{{"diff", "--cached"}};
    if (ask.scope == guards::CommitScope::all) {
        diffs.push_back({"diff"});
    }
    for (auto& args : diffs) {
        std::ranges::copy(kPlainDiff, std::back_inserter(args));
        const auto found = co_await scan(git_with(ask, std::move(args)), cwd, env);
        if (!found) {
            co_return std::format("not committed: lol could not check it for secrets first ({}).",
                                  found.error());
        }
        const auto verdict = guards::secrets_verdict(*found);
        if (const auto* const refused = std::get_if<guards::Redirect>(&verdict)) {
            co_return refused->message;
        }
    }
    co_return std::string();
}

// Why a push must not go: a commit no remote has yet holds a secret, however it was made (a script,
// a rebase, a hook that added a file). Empty: it may. Of a merge only what settling its conflicts
// added is read (`--remerge-diff`): what it brings has commits of its own.
asio::awaitable<std::string> GitStop::read_push(const guards::GitAsk& ask,
                                                const std::filesystem::path& cwd,
                                                const std::vector<std::string>& env) {
    const auto cannot = [](std::string_view why) {
        return std::format("not pushed: lol could not check it for secrets first ({}).", why);
    };
    if (ask.revs.empty()) {
        co_return std::string();
    }
    const auto log = [&](std::vector<std::string> how) {
        auto argv = git_with(ask, {"log", std::format("--since={}", spec_.since)});
        std::ranges::move(how, std::back_inserter(argv));
        std::ranges::copy(ask.revs, std::back_inserter(argv));
        std::ranges::copy(std::array{"--not", "--remotes", "--"}, std::back_inserter(argv));
        return argv;
    };
    auto ids = log({"--format=%H"});
    const auto list = co_await ask_git(std::move(ids), cwd, env, kMostRead);
    if (!list) {
        co_return cannot(list.error());
    }
    if (list->exit_code != 0) {
        co_return std::string(); // nothing goes by a name git does not know: the push says so
    }
    const auto commits = split(list->out, '\n');
    if (commits.empty()) {
        co_return std::string();
    }
    auto messages = log({"--no-merges", "--format=%B"});
    const auto said = co_await ask_git(std::move(messages), cwd, env, kMostRead);
    if (!said || said->exit_code != 0 || said->truncated || list->truncated) {
        co_return cannot(!said                  ? said.error()
                         : said->exit_code != 0 ? said->err
                                                : "more than 1 MiB of commit messages");
    }
    if (const auto bad = guards::scan_public_text(said->out, known())) {
        co_return std::format("not pushed: the message of a commit it sends is public text; {} "
                              "Write it anew first: `git commit --amend -m '…'` for the last one.",
                              *bad);
    }
    std::vector<std::string> how{"-p", "--format="};
    std::ranges::copy(kPlainDiff, std::back_inserter(how));
    how.emplace_back("--remerge-diff");
    auto all = co_await scan(log(how), cwd, env);
    if (!all) { // git before 2.35 has no such option: of a merge it then prints nothing
        how.pop_back();
        all = co_await scan(log(how), cwd, env);
    }
    if (!all) {
        co_return cannot(all.error());
    }
    if (all->empty()) {
        co_return std::string();
    }
    // Which of them, the oldest first: taking that one back takes the others along.
    for (const auto& commit : commits | std::views::reverse) {
        std::vector<std::string> show{"show"};
        std::ranges::copy(how, std::back_inserter(show));
        show.push_back(commit);
        const auto found = co_await scan(git_with(ask, std::move(show)), cwd, env);
        if (found && !found->empty()) {
            auto before = git_with(ask, {"rev-parse", "-q", "--verify", commit + "^"});
            const auto parent = co_await ask_git(std::move(before), cwd, env, 4096);
            const auto back = parent && parent->exit_code == 0
                                  ? std::format("`git reset --soft {}~1`", commit.substr(0, 12))
                                  : std::string("`git update-ref -d HEAD`");
            co_return guards::secrets_pushed(
                *found,
                std::format("commit {} holds that, and a later one that removes it leaves it in "
                            "the history. Take it back with {} on its branch (the files stay as "
                            "they are), ",
                            commit.substr(0, 12),
                            back));
        }
    }
    co_return guards::secrets_pushed(*all, "take that commit back, ");
}

} // namespace lol::tools
