#include "lol/app/link.hpp"

#include "lol/agent/judge.hpp"
#include "lol/app/log.hpp"
#include "lol/app/thread.hpp"
#include "lol/config/private_dir.hpp"
#include "lol/os/process.hpp"
#include "lol/ui/markdown.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <system_error>
#include <utility>

namespace lol::app {

namespace json = boost::json;

namespace {

constexpr const char* kVariable = "LOL_LINK";
constexpr std::size_t kArgMax = 2UZ * 1024;      // of a string in a tool's arguments
constexpr std::size_t kLineMax = 1024UZ * 1024;  // of `in`
constexpr std::size_t kReadAtOnce = 64UZ * 1024; // all a pipe holds
constexpr std::size_t kQuotedMax = 80;           // of a line that was refused
constexpr mode_t kPrivate = S_IRUSR | S_IWUSR;   // 0600

std::string words_of(int error) {
    return std::generic_category().message(error);
}

Error cannot_write(const std::filesystem::path& path, std::string_view why) {
    return setup_error(std::format("{}: cannot use {}: {}", kVariable, path.string(), why),
                       std::format("{}=<a directory of yours>, or unset {}", kVariable, kVariable));
}

os::Fd open_file(const std::filesystem::path& path, int flags) {
    return os::Fd{::open(path.c_str(), flags | O_CLOEXEC, kPrivate)};
}

std::filesystem::path state_beside(const std::filesystem::path& dir) {
    return dir / "state.json.tmp";
}

ssize_t write_once(int fd, std::string_view bytes) {
    ssize_t n = -1;
    do {
        n = ::write(fd, bytes.data(), bytes.size());
    } while (n < 0 && errno == EINTR);
    return n;
}

// The one byte that says something, and taking it back.
void mark(int fd) {
    [[maybe_unused]] const auto n = write_once(fd, "!"); // full: it says so already
}

void unmark(int fd) {
    std::array<char, 64> buf{};
    while (::read(fd, buf.data(), buf.size()) > 0) {
    }
}

struct Ready {
    bool in = false;
    bool nudge = false;
};

// Waits until one of the two can be read, a signal comes or `left` is over; `in` below 0 is left
// out. Not with poll(): on macOS that hears of a FIFO when a write to it is over, and one of more
// than a FIFO holds never is while nobody reads.
Ready wait_for(int in, int nudge, std::optional<std::chrono::microseconds> left) {
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(nudge, &readable);
    if (in >= 0) {
        FD_SET(in, &readable);
    }
    timeval time{};
    if (left) {
        const auto seconds = std::chrono::floor<std::chrono::seconds>(*left);
        time.tv_sec = seconds.count();
        time.tv_usec = static_cast<int>((*left - seconds).count()); // an int on macOS
    }
    if (::select(std::max(in, nudge) + 1, &readable, nullptr, nullptr, left ? &time : nullptr) <=
        0) {
        return {};
    }
    return {.in = in >= 0 && FD_ISSET(in, &readable) != 0,
            .nudge = FD_ISSET(nudge, &readable) != 0};
}

std::optional<Link::Input> input_of(std::string_view line) {
    boost::system::error_code failed;
    const auto value = json::parse(line, failed);
    const auto* object = failed ? nullptr : value.if_object();
    const auto* kind = object == nullptr ? nullptr : object->if_contains("t");
    if (kind == nullptr || !kind->is_string()) {
        return std::nullopt;
    }
    const std::string_view t = kind->get_string();
    if (t == "esc") {
        return Link::Esc{};
    }
    if (const auto* text = object->if_contains("text");
        t == "line" && text != nullptr && text->is_string()) {
        return Link::Line{std::string{text->get_string()}};
    }
    const auto* picks = object->if_contains("picks");
    if (t != "answer" || picks == nullptr || !picks->is_array()) {
        return std::nullopt;
    }
    Link::Answer answer;
    for (const auto& pick : picks->get_array()) {
        const auto index = pick.try_to_number<std::uint32_t>();
        if (!index || pick.is_double()) {
            return std::nullopt;
        }
        answer.picks.push_back(*index);
    }
    return answer;
}

} // namespace

std::filesystem::path take_link_dir() {
    // NOLINTBEGIN(concurrency-mt-unsafe): before any thread runs
    const char* const set = std::getenv(kVariable);
    std::filesystem::path dir{set == nullptr ? "" : set};
    ::unsetenv(kVariable);
    // NOLINTEND(concurrency-mt-unsafe)
    return dir;
}

std::expected<std::unique_ptr<Link>, Error> Link::open(const std::filesystem::path& dir,
                                                       const std::filesystem::path& cwd) {
    return open(dir, cwd, Pace{});
}

std::expected<std::unique_ptr<Link>, Error>
Link::open(const std::filesystem::path& dir, const std::filesystem::path& cwd, Pace pace) {
    if (dir.native().starts_with('~')) { // else a directory of that name comes to be in the repo
        return std::unexpected(cannot_write(dir, "no shell expanded its ~"));
    }
    auto files = open_files(cwd / dir); // an absolute `dir` stays what it is
    if (!files) {
        return std::unexpected(std::move(files.error()));
    }
    return std::unique_ptr<Link>{new Link{std::move(*files), cwd, pace}};
}

std::expected<Link::Files, Error> Link::open_files(const std::filesystem::path& dir) {
    if (const auto failed = config::create_private_dir(dir)) {
        return std::unexpected(cannot_write(dir, failed.message()));
    }
    Files files;
    files.dir = dir;
    const auto events = dir / "events.jsonl";
    files.events = open_file(events, O_RDWR | O_APPEND | O_CREAT);
    if (!files.events) {
        return std::unexpected(cannot_write(events, words_of(errno)));
    }
    struct stat now{};
    if (::fstat(files.events.get(), &now) == 0 && S_ISREG(now.st_mode)) {
        // Two of them would write over each other's state. A file system without locks says so with
        // another error, and is good enough for one.
        if (::flock(files.events.get(), LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK) {
            return std::unexpected(cannot_write(dir, "another lol writes there"));
        }
        (void)::fchmod(files.events.get(), kPrivate); // from an earlier lol it is that already
        char last = '\n';                             // a lol that was killed can leave half a line
        files.torn = now.st_size > 0 &&
                     ::pread(files.events.get(), &last, 1, now.st_size - 1) == 1 && last != '\n';
    }
    // What an earlier lol wrote there is not about this one. That the directory takes a new file is
    // found out now, not at the first state.
    const auto beside = state_beside(dir);
    if (!open_file(beside, O_WRONLY | O_CREAT)) {
        return std::unexpected(cannot_write(beside, words_of(errno)));
    }
    ::unlink(beside.c_str());
    ::unlink((dir / "state.json").c_str());

    const auto in = dir / "in";
    if (::mkfifo(in.c_str(), kPrivate) != 0 && errno != EEXIST) {
        return std::unexpected(cannot_write(in, words_of(errno)));
    }
    // This end first: the other one cannot be opened without it. Neither ever blocks here.
    files.in = open_file(in, O_RDONLY | O_NONBLOCK);
    if (!files.in || ::fstat(files.in.get(), &now) != 0) {
        return std::unexpected(cannot_write(in, words_of(errno)));
    }
    if (!S_ISFIFO(now.st_mode)) {
        return std::unexpected(cannot_write(in, "it is there, and no FIFO"));
    }
    files.in_kept = open_file(in, O_WRONLY | O_NONBLOCK);
    if (!files.in_kept) {
        return std::unexpected(cannot_write(in, words_of(errno)));
    }
    for (auto* pipe : {&files.waits, &files.nudge}) {
        std::array<int, 2> fds{-1, -1};
        if (os::pipe2(fds.data(), O_CLOEXEC | O_NONBLOCK) != 0) {
            return std::unexpected(cannot_write(dir, words_of(errno)));
        }
        pipe->read = os::Fd{fds[0]};
        pipe->write = os::Fd{fds[1]};
    }
    if (std::max(files.in.get(), files.nudge.read.get()) >= FD_SETSIZE) { // select() has no more
        return std::unexpected(cannot_write(dir, "too many files are open"));
    }
    return files;
}

Link::Link(Files files, const std::filesystem::path& cwd, Pace pace)
    : files_(std::move(files))
    , pace_(pace)
    , events_([this](std::string_view line) { return append_locked(line); },
              [this](std::string_view text) { return scrub_ ? scrub_(text) : std::string{text}; })
    , json_(events_)
    , changed_at_(std::chrono::system_clock::now()) {
    now_.cwd = cwd.string();
    events_.hello(now_.cwd);
    thread_ = start_thread([this](const std::stop_token& stop) { work(stop); });
}

Link::~Link() {
    thread_.request_stop();
    mark(files_.nudge.write.get());
}

// --- what is told -------------------------------------------------------------------------------

template <class Tell>
void Link::after_all(Tell tell) {
    const std::scoped_lock lock(mutex_);
    if (!closed_) {
        flush_all_locked();
        tell();
        nudge_locked();
    }
}

template <class Tell>
void Link::after_text_of(std::string_view agent, Tell tell) {
    const std::scoped_lock lock(mutex_);
    if (!closed_) {
        flush_locked(agent);
        tell();
    }
}

void Link::scrub_with(Scrub scrub) {
    const std::scoped_lock lock(mutex_);
    scrub_ = std::move(scrub);
}

void Link::session(std::int64_t id, const JsonEvents::Staff& staff) {
    after_all([&] {
        json_.settle();
        session_ = std::to_string(id);
        events_.session(session_, staff);
        now_ = {};
        told_ = false;
    });
}

void Link::now(LinkNow now, std::chrono::seconds elapsed) {
    const std::scoped_lock lock(mutex_);
    if (closed_) {
        return;
    }
    const bool starts = now.works && !now_.works;
    const bool first = !std::exchange(told_, true); // of its session: said whatever it is
    const auto before = std::exchange(now_, std::move(now));
    elapsed_ = elapsed;
    if (!first && now_ == before) {
        return;
    }
    dirty_ = true;
    if (starts) {
        told_status_ = Clock::now();
        status_ = {};
    }
    if (first || now_.state != before.state || now_.reason != before.reason) {
        flush_all_locked();
        events_.state(now_.state, now_.reason);
        changed_at_ = std::chrono::system_clock::now();
    }
    if (now_.todo != before.todo) {
        events_.todo(now_.todo);
    }
    if (now_.prs != before.prs) {
        events_.prs(now_.prs);
    }
    if (now_.ask && (!before.ask || before.ask->questions != now_.ask->questions)) {
        flush_all_locked();
        events_.asks(*now_.ask);
    }
    nudge_locked();
}

void Link::say(std::string_view text) {
    after_all([&] { events_.say(text); });
}

void Link::answered(const std::vector<agent::Decision>& decisions) {
    after_all([&] { events_.answered(decisions); });
}

void Link::pulse(const JsonEvents::Pulse& pulse) {
    after_all([&] { json_.pulse(pulse); });
}

void Link::ended(RunState state, std::string_view report, const ui::Report* measured) {
    after_all([&] {
        json_.settle();
        json_.status(now_.numbers);
        status_ = now_.numbers;
        events_.ended(state, report, measured);
    });
}

void Link::bye() {
    after_all([this] {
        if (told_ && dirty_) {
            write_state_locked();
        }
        events_.bye();
        closed_ = true;
    });
}

void Link::cut() {
    after_all([this] {
        if (told_ && dirty_) {
            write_state_locked();
        }
        closed_ = true;
    });
}

void Link::on_spent(const provider::UsageRecord& record) {
    const std::scoped_lock lock(mutex_);
    if (!closed_) {
        json_.on_spent(record);
    }
}

void Link::on_text(std::string_view agent, std::string_view delta) {
    const std::scoped_lock lock(mutex_);
    if (closed_) {
        return;
    }
    auto it = gathered_.find(agent);
    if (it == gathered_.end()) {
        it = gathered_.emplace(std::string{agent}, Gathered{.text = {}, .since = Clock::now()})
                 .first;
        nudge_locked();
    }
    it->second.text += delta;
}

void Link::on_lines_below(std::string_view text) {
    on_text("main", ui::literal(text)); // a page renders it
}

void Link::on_tool(std::string_view agent, const provider::ToolCall& call) {
    auto shown = call;
    scrub_args(shown, [](std::string_view text) { return shortened(text, kArgMax); });
    after_text_of(agent, [&] { json_.on_tool(agent, shown); });
}

void Link::on_tool_result(std::string_view agent, const provider::ToolResult& result) {
    after_text_of(agent, [&] { json_.on_tool_result(agent, result); });
}

void Link::on_agent(std::string_view name,
                    std::string_view role,
                    agent::AgentPhase state,
                    std::string_view model,
                    const std::vector<std::string>& files) {
    after_text_of(name, [&] { json_.on_agent(name, role, state, model, files); });
}

void Link::on_usage(std::string_view agent, std::string_view model, const provider::Usage& usage) {
    after_text_of(agent, [&] { json_.on_usage(agent, model, usage); });
}

void Link::on_judge(const agent::Verdict& verdict) {
    after_all([&] { json_.on_judge(verdict); });
}

void Link::on_compact(std::string_view agent, std::int64_t before, std::int64_t after) {
    after_text_of(agent, [&] { json_.on_compact(agent, before, after); });
}

void Link::on_park(const provider::Park& park) {
    after_all([&] { json_.on_park(park); });
}

void Link::on_wait(std::string_view provider,
                   std::chrono::system_clock::time_point since,
                   std::string_view why) {
    after_all([&] { json_.on_wait(provider, since, why); });
}

void Link::on_wait_over(std::string_view provider, bool answered) {
    after_all([&] { json_.on_wait_over(provider, answered); });
}

// In the words of the screen, which an older reader shows too.
void Link::on_queue(std::string_view agent,
                    std::string_view command,
                    const tools::HeavyWait& wait,
                    bool waits) {
    if (agent == "main" && waits) {
        on_notice(queue_line(command, wait));
    }
}

void Link::on_restart(std::string_view agent) {
    after_text_of(agent, [&] { json_.on_restart(agent); });
}

void Link::on_notice(std::string_view text) {
    after_all([&] { json_.on_notice(text); });
}

// --- what is written, and when ------------------------------------------------------------------

Link::Clock::time_point Link::due_locked() const {
    auto due = Clock::time_point::max();
    if (closed_) {
        return due;
    }
    for (const auto& [agent, gathered] : gathered_) {
        due = std::min(due, gathered.since + pace_.text);
    }
    if (now_.works && now_.numbers != status_) {
        due = std::min(due, told_status_ + pace_.status);
    }
    return std::min(due, state_due_locked());
}

Link::Clock::time_point Link::state_due_locked() const {
    if (!told_ || (!dirty_ && !now_.works)) {
        return Clock::time_point::max();
    }
    // The first at once. The clock's zero is no "long ago": the machine may have started just now.
    return wrote_state_ ? *wrote_state_ + (dirty_ ? pace_.state : pace_.beat) : Clock::time_point{};
}

void Link::write_due_locked(Clock::time_point now) {
    if (closed_) {
        return;
    }
    for (auto it = gathered_.begin(); it != gathered_.end();) {
        const auto agent = it->first;
        const bool due = it->second.since + pace_.text <= now;
        ++it; // a flush takes the entry out
        if (due) {
            flush_locked(agent);
        }
    }
    if (now_.works && now_.numbers != status_ && told_status_ + pace_.status <= now) {
        status_ = now_.numbers;
        told_status_ = now;
        json_.status(status_);
    }
    if (state_due_locked() <= now) {
        write_state_locked();
    }
}

void Link::nudge_locked() {
    if (const auto due = due_locked(); due < sleeps_until_) {
        sleeps_until_ = due;
        mark(files_.nudge.write.get());
    }
}

void Link::flush_locked(std::string_view agent) {
    if (const auto it = gathered_.find(agent); it != gathered_.end()) {
        const auto text = std::move(it->second.text);
        gathered_.erase(it);
        json_.on_text(agent, text);
    }
}

void Link::flush_all_locked() {
    while (!gathered_.empty()) {
        flush_locked(std::string{gathered_.begin()->first});
    }
}

void Link::failed_locked(std::string_view what, int error) {
    if (!std::exchange(failed_, true)) {
        log::warn("LOL_LINK: {}: {}: the run goes on, what cannot be written there is lost",
                  what,
                  words_of(error));
    }
}

// In one write, so that a reader never sees two lines mixed. One that came out in part gets its end
// with the next, and is a line that is no JSON.
bool Link::append_locked(std::string_view line) {
    const auto bytes = (files_.torn ? "\n" : "") + std::string{line};
    const auto n = write_once(files_.events.get(), bytes);
    if (n == std::ssize(bytes)) {
        files_.torn = false;
        return true;
    }
    failed_locked("events.jsonl", n < 0 ? errno : ENOSPC);
    files_.torn = files_.torn || n > 0;
    return false;
}

void Link::write_state_locked() {
    wrote_state_ = Clock::now(); // one that fails is tried again as late as one that did not
    dirty_ = false;
    const auto beside = state_beside(files_.dir);
    const auto text = events_.state_file(now_, session_, changed_at_, elapsed_);
    int error = 0;
    {
        const auto file = open_file(beside, O_WRONLY | O_CREAT | O_TRUNC);
        if (!file) {
            error = errno;
        } else if (const auto n = write_once(file.get(), text); n != std::ssize(text)) {
            error = n < 0 ? errno : ENOSPC;
        }
    }
    if (error == 0 && std::rename(beside.c_str(), (files_.dir / "state.json").c_str()) != 0) {
        error = errno;
    }
    if (error != 0) {
        dirty_ = true;
        ::unlink(beside.c_str());
        failed_locked("state.json", error);
    }
}

// --- `in` ---------------------------------------------------------------------------------------

void Link::work(const std::stop_token& stop) {
    while (!stop.stop_requested()) {
        auto due = Clock::time_point::max();
        {
            const std::scoped_lock lock(mutex_);
            write_due_locked(Clock::now());
            due = sleeps_until_ = due_locked();
        }
        std::optional<std::chrono::microseconds> left;
        if (due != Clock::time_point::max()) {
            left = std::max(std::chrono::ceil<std::chrono::microseconds>(due - Clock::now()),
                            std::chrono::microseconds{0});
        }
        // What the host has not taken is not added to: the FIFO fills, and its writer waits.
        // take() ends the sleep.
        const auto ready =
            wait_for(waiting() ? -1 : files_.in.get(), files_.nudge.read.get(), left);
        if (ready.nudge) {
            unmark(files_.nudge.read.get());
        }
        if (ready.in) {
            read_in();
        }
        tell_host();
    }
}

void Link::read_in() {
    std::string buf(kReadAtOnce, '\0');
    if (const auto n = ::read(files_.in.get(), buf.data(), buf.size()); n > 0) {
        take_bytes(std::string_view{buf}.substr(0, static_cast<std::size_t>(n)));
    }
}

void Link::take_bytes(std::string_view bytes) {
    while (!bytes.empty()) {
        const auto end = bytes.find('\n');
        const auto some = bytes.substr(0, end);
        too_long_ = too_long_ || part_.size() + some.size() > kLineMax;
        if (too_long_) {
            part_.clear();
        } else {
            part_ += some;
        }
        if (end == std::string_view::npos) {
            return;
        }
        bytes.remove_prefix(end + 1);
        const auto line = std::exchange(part_, {});
        if (std::exchange(too_long_, false)) {
            push(Refused{std::format("a line of `in` is over {} KiB: skipped", kLineMax / 1024)});
        } else if (line.find_first_not_of(" \t\r") != std::string::npos) {
            auto input = input_of(line);
            push(input ? std::move(*input)
                       : Refused{.why = "a line of `in` is no `line`, `esc` or `answer`: ",
                                 .line = line});
        }
    }
}

void Link::push(Input input) {
    const std::scoped_lock lock(in_mutex_);
    if (inbox_.empty()) {
        mark(files_.waits.write.get());
    }
    inbox_.push_back(std::move(input));
}

std::optional<Link::Input> Link::take() {
    std::unique_lock in(in_mutex_);
    if (inbox_.empty()) {
        return std::nullopt;
    }
    auto input = std::move(inbox_.front());
    inbox_.pop_front();
    if (inbox_.empty()) {
        unmark(files_.waits.read.get());
        mark(files_.nudge.write.get()); // the thread may read on
    }
    in.unlock();
    // Only now: a line can come before the session whose keys scrub_with() has.
    if (auto* const refused = std::get_if<Refused>(&input);
        refused != nullptr && !refused->line.empty()) {
        const std::scoped_lock lock(mutex_);
        const auto line = std::exchange(refused->line, {});
        refused->why += shortened(scrub_ ? scrub_(line) : line, kQuotedMax);
    }
    return input;
}

void Link::on_waiting(std::function<void()> heard) {
    {
        const std::scoped_lock lock(host_mutex_);
        heard_ = std::move(heard);
    }
    mark(files_.nudge.write.get()); // what came before is heard, too
}

void Link::tell_host() {
    const std::scoped_lock lock(host_mutex_);
    if (heard_ && waiting()) {
        heard_();
    }
}

bool Link::waiting() const {
    const std::scoped_lock lock(in_mutex_);
    return !inbox_.empty();
}

} // namespace lol::app
