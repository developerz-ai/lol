#include "lol/app/shell.hpp"

#include "lol/app/secret_env.hpp"
#include "lol/config/scrub.hpp"
#include "lol/tools/process.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <charconv>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace lol::app {

namespace {

// Lazily started: its body runs wherever it is co_spawned.
boost::asio::awaitable<std::expected<CommandResult, std::string>>
run_sh(std::string command,
       std::filesystem::path cwd,
       std::chrono::milliseconds timeout,
       CommandOwner owner) {
    const std::vector<std::string> argv{"sh", "-c", std::move(command)};
    co_return run_command(argv, cwd, timeout, owner);
}

// `@@ -12,3 +14,0 @@` → {12, 14}; nullopt when it is no hunk header.
std::optional<std::pair<std::uint64_t, std::uint64_t>> hunk_start(std::string_view line) {
    const auto number_after = [line](char sign) -> std::optional<std::uint64_t> {
        const auto at = line.find(sign, 2);
        if (at == std::string_view::npos) {
            return std::nullopt;
        }
        std::uint64_t n = 0;
        const auto* begin = line.data() + at + 1;
        const auto [end, ec] = std::from_chars(begin, line.data() + line.size(), n);
        return ec == std::errc{} && end != begin ? std::optional{n} : std::nullopt;
    };
    const auto old_start = number_after('-');
    const auto new_start = number_after('+');
    if (!old_start || !new_start) {
        return std::nullopt;
    }
    return std::pair{*old_start, *new_start};
}

} // namespace

boost::asio::awaitable<std::expected<agent::ShellResult, std::string>>
ProcessShell::run(std::string command, std::filesystem::path cwd) {
    namespace asio = boost::asio;
    // co_spawn runs the blocking call on the pool and resumes this coroutine on its own
    // executor with the result. (co_await post(blocking_, use_awaitable) would not move it:
    // the completion is dispatched back to the awaiting coroutine's executor.)
    // On a strand: an Esc is delivered to the spawned coroutine on the pool, and without one that
    // is another of its threads, while the coroutine runs.
    auto ran = co_await asio::co_spawn(asio::make_strand(blocking_),
                                       run_sh(std::move(command), std::move(cwd), timeout_, owner_),
                                       asio::use_awaitable);
    if (!ran) {
        co_return std::unexpected(ran.error());
    }
    auto output = ran->out + ran->err.shown();
    if (ran->exit != 0) { // whoever asked quotes a line of it, by which nobody knows a key
        output = config::scrubbed_lines(output, owner_.scrubber ? owner_.scrubber() : nullptr);
    }
    co_return agent::ShellResult{
        .exit_code = ran->exit, .output = std::move(output), .truncated = ran->truncated};
}

boost::asio::awaitable<std::expected<ProcessShell::Scan, std::string>>
ProcessShell::loosened(std::string commit, std::filesystem::path cwd, std::string to) {
    // Named first: GCC 14 cannot compile a braced list with temporaries inside a co_await.
    std::vector<std::string> argv{
        "git", "diff", "-U0", "--no-color", "--no-ext-diff", "--no-renames", std::move(commit)};
    if (!to.empty()) {
        argv.push_back(std::move(to));
    }
    DiffScanner scanner;
    const auto ran = co_await stream(std::move(argv),
                                     std::move(cwd),
                                     [&scanner](std::string_view chunk) { scanner.feed(chunk); });
    if (!ran) {
        co_return std::unexpected(ran.error());
    }
    Scan out{.rows = scanner.finish()};
    out.floors = scanner.floors();
    co_return out;
}

boost::asio::awaitable<std::expected<void, std::string>>
ProcessShell::stream(std::vector<std::string> argv,
                     std::filesystem::path cwd,
                     std::function<void(std::string_view)> on_out) {
    // Asynchronous on the caller's executor: no pool thread is held while git writes, and the
    // caller's cancellation kills it.
    const auto what = argv.at(0) + " " + argv.at(1);
    if (argv.front() == "git") {
        // `git diff` would lock the user's index to note which files are unchanged, whatever
        // GIT_OPTIONAL_LOCKS says, and leave the lock when the session ends and kills it.
        argv.insert(argv.begin() + 1, {"-c", "diff.autoRefreshIndex=false"});
    }
    // Without the provider keys: a repository can have git run a program (textconv, a filter).
    tools::ChildEnv env;
    if (owner_.secrets != nullptr) {
        env.strip = owner_.secrets->names();
    }
    tools::SpawnSpec spec{
        .argv = std::move(argv), .cwd = std::move(cwd), .env = tools::child_environment(env)};
    const auto* const known = owner_.scrubber ? owner_.scrubber() : nullptr;
    auto ran = co_await tools::stream_command(
        std::move(spec),
        known,
        [&on_out](std::string_view chunk) { // the stream ends before this frame does
            on_out(chunk);
            return true;
        },
        kScanSilence);
    if (!ran) {
        co_return std::unexpected(ran.error());
    }
    if (ran->exit_code != 0) {
        co_return std::unexpected(
            std::format("{}: exit {}: {}", what, ran->exit_code, ran->err.shown()));
    }
    co_return std::expected<void, std::string>{};
}

// ---- diff scanner ----------------------------------------------------------------------------

void DiffScanner::feed(std::string_view chunk) {
    while (!chunk.empty()) {
        const auto eol = chunk.find('\n');
        const auto part = chunk.substr(0, eol);
        if (!dropping_) {
            const auto room = kLineMax - std::min(kLineMax, partial_.size());
            partial_.append(part.substr(0, room));
            dropping_ = part.size() > room;
        }
        if (eol == std::string_view::npos) {
            return;
        }
        chunk.remove_prefix(eol + 1);
        if (dropping_ && !in_header_ && partial_.starts_with('+')) {
            unscanned(); // what it adds past its first MiB is not seen: said, not hidden
        }
        line(partial_);
        partial_.clear();
        dropping_ = false;
    }
}

void DiffScanner::line(std::string_view text) {
    if (text.starts_with("diff --git ")) {
        flush();
        header_.assign(text).push_back('\n');
        in_header_ = true;
        return;
    }
    if (text.starts_with("@@")) {
        flush();
        in_header_ = false;
        if (const auto start = hunk_start(text)) {
            old_line_ = start->first;
            new_line_ = start->second;
        }
        return;
    }
    if (in_header_) {
        header_.append(text).push_back('\n');
        return;
    }
    if (body_.empty()) {
        body_old_ = old_line_;
        body_new_ = new_line_;
        olds_ = news_ = 0;
    }
    body_.append(text).push_back('\n');
    const char kind = text.empty() ? ' ' : text.front();
    if (kind == '\\') { // `\ No newline at end of file` is on neither side
        return;
    }
    if (kind != '+') {
        ++old_line_;
        ++olds_;
    }
    if (kind != '-') {
        ++new_line_;
        ++news_;
    }
    if (body_.size() >= kScanPiece) {
        flush();
    }
}

void DiffScanner::unscanned() {
    // `diff --git a/x b/x`: the new side's name.
    const auto at = header_.find(" b/");
    const auto name = at == std::string::npos
                          ? std::string_view{}
                          : std::string_view{header_}.substr(at + 3, header_.find('\n') - at - 3);
    out_.push_back({.file = std::string{name},
                    .line = new_line_,
                    .what = std::format("not scanned past its first {} MiB: a line that long",
                                        kLineMax >> 20U),
                    .text = {}});
}

void DiffScanner::flush() {
    if (body_.empty()) {
        return;
    }
    // One buffer for every piece: a 100 MB diff costs one 1 MiB allocation here, not a hundred.
    piece_.assign(header_);
    piece_ += std::format("@@ -{},{} +{},{} @@\n", body_old_, olds_, body_new_, news_);
    piece_.append(body_);
    body_.clear();
    ++pieces_;
    scan_.feed(piece_);
}

std::vector<guards::Loosening> DiffScanner::finish() {
    if (!partial_.empty()) {
        if (dropping_ && !in_header_ && partial_.starts_with('+')) {
            unscanned();
        }
        line(partial_);
        partial_.clear();
    }
    flush();
    auto found = scan_.finish();
    std::ranges::move(std::exchange(out_, {}), std::back_inserter(found));
    return found;
}

} // namespace lol::app
