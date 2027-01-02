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
#include <charconv>
#include <chrono>
#include <cstddef>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace lol::tools {

namespace asio = boost::asio;

namespace {

constexpr std::chrono::milliseconds kGitSilence{120'000}; // a diff of any size, as git writes on
constexpr std::size_t kMostRead = 1UZ << 20U;             // of a message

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

// Does this `NAME=value` say which repository and which configuration git takes?
bool git_goes_by(std::string_view row) {
    static constexpr std::array<std::string_view, 6> kNames{"GIT_CONFIG_",
                                                            "GIT_DIR=",
                                                            "GIT_WORK_TREE=",
                                                            "GIT_INDEX_FILE=",
                                                            "HOME=",
                                                            "XDG_CONFIG_HOME="};
    return std::ranges::any_of(kNames, [row](auto name) { return row.starts_with(name); });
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

// Git's error when it did not do as told; empty: it did.
std::string failed(const std::expected<StreamEnd, std::string>& ran) {
    if (!ran) {
        return ran.error();
    }
    return ran->stopped || ran->exit_code == 0
               ? std::string()
               : std::format("git exit {}: {}", ran->exit_code, ran->err.shown());
}

// Hands each whole line that comes in pieces to `take`.
class Lines {
public:
    explicit Lines(std::function<void(std::string_view)> take) : take_(std::move(take)) {}

    bool operator()(std::string_view chunk) {
        for (auto end = chunk.find('\n'); end != std::string_view::npos; end = chunk.find('\n')) {
            begun_ += chunk.substr(0, end);
            take_(begun_);
            begun_.clear();
            chunk.remove_prefix(end + 1);
        }
        begun_ += chunk;
        return true;
    }

private:
    std::function<void(std::string_view)> take_;
    std::string begun_;
};

std::string message_refused(std::string_view why) {
    return std::format("not committed: the commit message is public text, and {}", why);
}

// Did this step of a reflog (`commit (amend): fix it`) make the commit that HEAD or a branch then
// stood at? The others go to one that was there.
bool makes_commit(std::string_view step) {
    const auto how = step.substr(0, step.find(": "));
    const auto what = step.substr(std::min(how.size() + 2, step.size()));
    constexpr std::array<std::string_view, 7> kMakes{
        "commit", "revert", "cherry-pick", "am", "merge ", "pull", "rebase"};
    return std::ranges::any_of(kMakes, [&how](auto one) { return how.starts_with(one); }) &&
           !how.ends_with("(start)") && !how.ends_with("(finish)") && !how.ends_with("(abort)") &&
           what != "Fast-forward" && what != "fast-forward";
}

// What a push sends, read as `git log -p` prints it, the oldest commit first, up to the first one
// that must not go. It holds one message at a time, and of the changes nothing.
class Outgoing {
public:
    // The NUL that starts a commit stands where a line starts: no line of a diff has one there.
    static constexpr const char* kFormat = "--format=%x00%H %P%n%B%x00";

    explicit Outgoing(const config::Scrubber* known) : known_(known) {}

    // False: no more is needed.
    bool feed(std::string_view chunk) {
        while (!chunk.empty() && refusal_.empty()) {
            auto end = chunk.find('\0');
            if (in_head_) {
                head_ += chunk.substr(0, end);
                if (head_.size() > kMostRead) {
                    refusal_ = "not pushed: lol could not check it for secrets first (more than 1 "
                               "MiB of commit message).";
                } else if (end != std::string_view::npos) {
                    in_head_ = line_starts_ = false;
                    read_message();
                }
            } else {
                while (end != std::string_view::npos &&
                       (end == 0 ? !line_starts_ : chunk[end - 1] != '\n')) {
                    end = chunk.find('\0', end + 1); // a file's own
                }
                const auto changes = chunk.substr(0, end);
                changes_->feed(changes);
                line_starts_ = changes.empty() ? line_starts_ : changes.ends_with('\n');
                if (end != std::string_view::npos) {
                    read_changes();
                    in_head_ = true;
                    head_.clear();
                }
            }
            chunk.remove_prefix(std::min(end, chunk.size() - 1) + 1);
        }
        return refusal_.empty();
    }

    // Why it must not go, once all of it was read; empty: it may.
    std::string finish() && {
        if (refusal_.empty()) {
            read_changes();
        }
        return std::move(refusal_);
    }

private:
    [[nodiscard]] std::string_view commit() const { return std::string_view(head_).substr(0, 12); }

    void read_message() {
        const auto message = std::string_view(head_).substr(head_.find('\n') + 1);
        if (const auto bad = guards::scan_public_text(message, known_)) {
            refusal_ = std::format(
                "not pushed: the message of a commit it sends ({0}) is public text; {1}. Write it "
                "anew: `git commit --amend -m '…'` when it is the last one, else `git reset --soft "
                "{0}~1` on its branch (the files stay as they are) and commit again.",
                commit(),
                *bad);
        }
    }

    // All of them were read: those of the commit whose head came last.
    void read_changes() {
        const auto hits = std::move(*changes_).finish();
        changes_ = std::make_unique<guards::SecretScanner>(known_);
        if (hits.empty()) {
            return;
        }
        // Its parents stand behind it on the first line.
        const bool first = head_.find(' ') + 1 == head_.find('\n');
        refusal_ = guards::secrets_pushed(
            hits,
            std::format("commit {} holds that, and a later one that removes it leaves it in the "
                        "history. Take it back with {} on its branch (the files stay as they "
                        "are), ",
                        commit(),
                        first ? std::string("`git update-ref -d HEAD`")
                              : std::format("`git reset --soft {}~1`", commit())));
    }

    const config::Scrubber* known_;
    std::unique_ptr<guards::SecretScanner> changes_ = // of the commit being read
        std::make_unique<guards::SecretScanner>(known_);
    std::string head_; // `<commit> <parents>`, then the message
    bool in_head_ = false;
    bool line_starts_ = true;
    std::string refusal_;
};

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
    // Its first words are the directory and what git goes by of the shell's exported variables; in
    // a subshell without a trace, which would print them, and with the IFS that splits their names.
    // What cannot be written there is `__lol_w`, in the words of whoever tried: a full disk is no
    // silence of lol's. For Bash 3.2 `cat` writes, as its `printf` fails without a word, and the
    // parentheses are in pairs, as it counts them inside a `$(`.
    // Its own names all start with `__lol_`: a `local` hides the user's exported variable of that
    // name from the program that runs below it, and fails on a readonly one.
    constexpr std::string_view kFunctions =
        R"(__lol_sh=$$; trap 'exit 1' USR1; )"
        R"(__lol_was() {{ if declare -F "__lol_was_$1" >/dev/null; then "__lol_was_$@"; return; fi; )"
        R"(local __lol_at; __lol_at=$(type -P "$1") || __lol_at=; )"
        R"(if [ -z "$__lol_at" ] || declare -F "$__lol_at" >/dev/null; then command "$@"; )"
        R"(else shift; "$__lol_at" "$@"; fi; }}; )"
        R"(__lol_run() {{ local __lol_a= __lol_d= __lol_w=; )"
        R"(for __lol_a; do case $__lol_a in commit|push) break;; esac; __lol_a=; done; )"
        R"(if [ -n "$__lol_a" ]; then __lol_a=; )"
        R"(if __lol_w=$(mktemp -d {0}/XXXXXX 2>&1) && __lol_d=$__lol_w && )"
        R"(__lol_w=$(mkfifo "$__lol_d/go" 2>&1 && )"
        R"((unset IFS; __lol_e=("$PWD"); for __lol_a in ${{!GIT_CONFIG_@}} )"
        R"(GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE HOME XDG_CONFIG_HOME; do )"
        R"(case $(declare -p $__lol_a) in (declare\ -*x*\ $__lol_a=*) )"
        R"(__lol_e+=("$__lol_a=${{!__lol_a}}");; esac; done; )"
        R"(printf '%s\0' "${{__lol_e[@]}}" '' "$@" | cat 2>&7 >"$__lol_d/ask") 7>&1 2>/dev/null); )"
        R"(then )"
        R"({{ echo "${{__lol_d##*/}}" >&8 && IFS= read -r -t {1} __lol_a <&9 || __lol_a=; )"
        R"(if [ "$__lol_a" = input ]; then __lol_a=; __lol_w=$(cat 2>&1 >"$__lol_d/in") && )"
        R"(echo "${{__lol_d##*/}}" >&8 && IFS= read -r -t {1} __lol_a <&9 || __lol_a=; fi; )"
        R"(}} 8<>{0}/ask 9<>"$__lol_d/go"; fi; )"
        R"(if [ "$__lol_a" != go ]; then [ -d {0} ] || __lol_w=; )"
        R"(if [ -n "$__lol_w" ]; then )"
        R"(echo "stopped before $1: lol cannot write in "{0}": ${{__lol_w##*: }}" >&2; )"
        R"(elif [ -z "$__lol_a" ]; then echo "stopped before $1: lol did not answer" >&2; fi; )"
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
        const auto awaited = co_await asio::async_read_until(
            asked_, asio::dynamic_buffer(asked, 4096), '\n', asio::as_tuple(asio::use_awaitable));
        const auto& [ec, n] = awaited;
        if (ec) {
            co_return;
        }
        const auto at = dir_ / std::filesystem::path(asked.substr(0, n - 1)).filename();
        asked.erase(0, n);
        asking(true);
        // One that takes too long is answered with a stop.
        auto answered = co_await asio::co_spawn(
            strand_,
            answer(at),
            asio::cancel_after(spec_.longest, asio::as_tuple(asio::use_awaitable)));
        auto& [failed, said] = answered;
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
    // The directory, what git goes by of the shell's, an empty one, and what it runs.
    const auto end = std::ranges::find(words, "");
    if (end == words.begin() || std::distance(end, words.end()) < 2) {
        co_return stop("stopped before git ran: lol could not read what the shell asked.");
    }
    const std::filesystem::path cwd(words.front());
    auto env = spec_.env;
    // `GIT_CONFIG` is another file for `git config` alone: a push goes by the real one.
    std::erase_if(env, [](const std::string& row) {
        return git_goes_by(row) || row.starts_with("GIT_CONFIG=");
    });
    env.insert(env.end(), words.begin() + 1, end);
    env.emplace_back("LC_ALL=C");
    env.emplace_back("GIT_OPTIONAL_LOCKS=0");
    words.erase(words.begin(), end + 1);
    auto ask = guards::read_git(words, cwd);
    for (const auto& row : ask.env | std::views::filter(git_goes_by)) {
        const auto name = row.substr(0, row.find('=') + 1);
        std::erase_if(env, [&name](const std::string& e) { return e.starts_with(name); });
        env.push_back(row);
    }
    if (ask.git.empty()) {
        co_return go; // `git log commit`
    }
    if (!ask.unseen.empty()) {
        co_return stop(std::move(ask.unseen));
    }
    if (ask.scope == guards::CommitScope::none) {
        std::string rows;
        const std::vector<std::vector<std::string>> asks{
            {"config", "-z", "--get-regexp", std::string(guards::kPushConfig)},
            {"for-each-ref", std::string(guards::kPushRefs), "refs/heads", "refs/remotes/**/HEAD"}};
        for (const auto& args : asks) {
            const auto read =
                co_await run_git(git_with(ask, args), cwd, env, [&rows](std::string_view chunk) {
                    rows += chunk;
                    return true;
                });
            // 1: there is no such row
            if (!read || (read->exit_code != 0 && read->exit_code != 1)) {
                co_return stop(std::format("not pushed: lol could not read where it goes ({}).",
                                           failed(read)));
            }
        }
        ask = guards::read_git(words, cwd, rows);
        if (!ask.refusal.empty()) {
            co_return stop(ask.refusal);
        }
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

// What a git command prints goes to `on_out` as it comes, which returns false once it has enough.
// No size limit, only the silence window: a git that stops writing is stuck.
asio::awaitable<std::expected<StreamEnd, std::string>>
GitStop::run_git(std::vector<std::string> argv,
                 const std::filesystem::path& cwd,
                 const std::vector<std::string>& env,
                 std::function<bool(std::string_view)> on_out) {
    SpawnSpec spec{.argv = std::move(argv), .cwd = cwd, .env = env, .hooks = spec_.hooks};
    co_return co_await stream_command(std::move(spec), known(), std::move(on_out), kGitSilence);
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
        // Not to lock the index, which `git diff` does whatever GIT_OPTIONAL_LOCKS says.
        diffs.push_back({"-c", "diff.autoRefreshIndex=false", "diff"});
    }
    for (auto& args : diffs) {
        std::ranges::copy(kPlainDiff, std::back_inserter(args));
        guards::SecretScanner scanner(known());
        const std::function<bool(std::string_view)> scan = [&scanner](std::string_view chunk) {
            scanner.feed(chunk);
            return true;
        };
        const auto diff = co_await run_git(git_with(ask, std::move(args)), cwd, env, scan);
        if (const auto why = failed(diff); !why.empty()) {
            // Where there is no repository, `git diff` says only which options it has there.
            auto where = git_with(ask, {"rev-parse", "--git-dir"});
            const auto repo =
                co_await run_git(std::move(where), cwd, env, [](std::string_view) { return true; });
            const auto none = failed(repo);
            co_return std::format("not committed: lol could not check it for secrets first ({}).",
                                  none.empty() ? why : none);
        }
        const auto verdict = guards::secrets_verdict(std::move(scanner).finish());
        if (const auto* const refused = std::get_if<guards::Redirect>(&verdict)) {
            co_return refused->message;
        }
    }
    co_return std::string();
}

// The commits a push sends that its remote has not, as far as the clone knows, and that were made
// since `since`, the oldest first. What another remote has is new to this one. None for a name git
// does not know: the push says so itself.
asio::awaitable<std::expected<std::vector<std::string>, std::string>>
GitStop::unsent(const guards::GitAsk& ask,
                const std::filesystem::path& cwd,
                const std::vector<std::string>& env) {
    std::vector<std::string> out;
    std::unordered_set<std::string> made; // since then, whatever date they say
    bool older = false;
    const auto list = [&] {
        auto argv = git_with(ask, {"rev-list", "--reverse", "--timestamp"});
        std::ranges::copy(ask.revs, std::back_inserter(argv));
        argv.emplace_back("--not");
        std::ranges::copy(ask.has, std::back_inserter(argv));
        argv.emplace_back("--");
        return run_git(std::move(argv), cwd, env, Lines([&](std::string_view line) {
                           std::int64_t at = 0;
                           (void)std::from_chars(line.data(), line.data() + line.size(), at);
                           if (std::string hash(line.substr(line.find(' ') + 1));
                               at >= spec_.since || made.contains(hash)) {
                               out.push_back(std::move(hash));
                           } else {
                               older = true;
                           }
                       }));
    };
    auto listed = co_await list();
    if (listed && older) {
        // `git am` and a rebase can keep an old date: a reflog has the time of the step.
        auto steps = git_with(ask,
                              {"log",
                               "-g",
                               "--no-show-signature",
                               std::format("--since=@{}", spec_.since),
                               "--format=%H %gs",
                               "HEAD",
                               "--branches"});
        const auto read = co_await run_git(
            std::move(steps), cwd, env, Lines([&made](std::string_view line) {
                const auto hash = line.substr(0, line.find(' '));
                if (makes_commit(line.substr(std::min(hash.size() + 1, line.size())))) {
                    made.emplace(hash);
                }
            }));
        if (const auto why = failed(read); !why.empty()) {
            co_return std::unexpected(why);
        }
        std::ranges::for_each(out, [&made](const std::string& hash) { made.erase(hash); });
        if (!made.empty()) {
            out.clear();
            listed = co_await list();
        }
    }
    if (!listed) {
        co_return std::unexpected(listed.error());
    }
    co_return out;
}

// Why a push must not go: a commit that is new to its remote holds a secret, however it was made (a
// script, a rebase, a hook that added a file). Empty: it may. Of a merge its message is read and
// what settling its conflicts added (`--remerge-diff`): what it brings has commits of its own.
asio::awaitable<std::string> GitStop::read_push(const guards::GitAsk& ask,
                                                const std::filesystem::path& cwd,
                                                const std::vector<std::string>& env) {
    const auto cannot = [](std::string_view why) {
        return std::format("not pushed: lol could not check it for secrets first ({}).", why);
    };
    if (ask.revs.empty()) {
        co_return std::string();
    }
    const auto commits = co_await unsent(ask, cwd, env);
    if (!commits) {
        co_return cannot(commits.error());
    }
    constexpr std::size_t kAtOnce = 5'000; // of the names that one command line can hold
    std::vector<std::string> how{
        "log", "--no-walk=unsorted", "--no-show-signature", "--root", "-p", Outgoing::kFormat};
    std::ranges::copy(kPlainDiff, std::back_inserter(how));
    how.emplace_back("--remerge-diff");
    for (auto left = std::span(*commits); !left.empty();) {
        const auto some = left.first(std::min(left.size(), kAtOnce));
        Outgoing sent(known());
        auto argv = git_with(ask, how);
        std::ranges::copy(some, std::back_inserter(argv));
        argv.emplace_back("--");
        const auto read =
            co_await run_git(std::move(argv), cwd, env, [&sent](std::string_view chunk) {
                return sent.feed(chunk);
            });
        if (read && read->exit_code != 0 && !read->stopped && how.back() == "--remerge-diff") {
            how.pop_back(); // git before 2.35 has no such option: of a merge it prints no changes
            continue;
        }
        if (const auto why = failed(read); !why.empty()) {
            co_return cannot(why);
        }
        if (auto why = std::move(sent).finish(); !why.empty()) {
            co_return why;
        }
        left = left.subspan(some.size());
    }
    co_return std::string();
}

} // namespace lol::tools
