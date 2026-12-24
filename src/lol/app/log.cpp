#include "lol/app/log.hpp"

#include "lol/config/fd.hpp"
#include "lol/config/private_dir.hpp"
#include "lol/config/scrub.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace lol::app::log {

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kFileBytes = 5UZ * 1024 * 1024;
constexpr int kFiles = 5; // lol.log, lol.1.log … lol.4.log, oldest last

std::string errno_text(int err) {
    return std::generic_category().message(err);
}

// "2026-12-16T08:01:46.123 4242 ": local time, then the pid, as several lols share the file.
std::string prefix() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() %
        1000;
    std::tm t{};
    ::localtime_r(&seconds, &t);
    return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03} {} ",
                       t.tm_year + 1900,
                       t.tm_mon + 1,
                       t.tm_mday,
                       t.tm_hour,
                       t.tm_min,
                       t.tm_sec,
                       ms,
                       ::getpid());
}

// The log file. Each line is one append straight to the kernel: a lol that is killed keeps every
// line, and lines of several processes never mix. Used under g_mutex.
class File {
public:
    static std::expected<File, std::string> open(fs::path dir) {
        File file(std::move(dir));
        if (const int err = file.reopen(); err != 0) {
            return std::unexpected(errno_text(err));
        }
        file.lock_ = config::Fd{::open(file.dir_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
        if (!file.lock_) {
            return std::unexpected(errno_text(errno));
        }
        return file;
    }

    // A line that cannot be written (a full disk) is dropped: there is nowhere to report it but
    // the log. Once a line fits again, a note after it says how many are missing before it, and
    // why; it comes second so it never takes the room the line needed.
    void append(std::string_view line) {
        const auto text = std::format("{}{}\n", prefix(), line);
        const Shared no_rotation(lock_.get());
        rotate_before(text.size());
        if (const int err = write(text); err != 0) {
            ++lost_;
            why_ = err;
            return;
        }
        if (lost_ > 0 && write(std::format("{}warn {} log lines lost before the one above: {}\n",
                                           prefix(),
                                           lost_,
                                           errno_text(why_))) == 0) {
            lost_ = 0;
        }
    }

private:
    // The lock on the log directory that all lols share: held shared from checking the file to the
    // end of the append, exclusively to rotate, so no line goes to a file that is rotated away.
    // Nobody waits long: a stopped lol may hold it, and it must not silence the others. Past the
    // wait the line is written without the lock; write() notices if its file was deleted meanwhile.
    class Shared {
    public:
        explicit Shared(int fd) : fd_(fd) { (void)take(fd, LOCK_SH); }

        Shared(const Shared&) = delete;
        Shared& operator=(const Shared&) = delete;
        Shared(Shared&&) = delete;
        Shared& operator=(Shared&&) = delete;

        ~Shared() { ::flock(fd_, LOCK_UN); }

    private:
        int fd_;
    };

    static bool take(int fd, int operation) {
        for (int i = 0; i < 20; ++i) {
            if (::flock(fd, operation | LOCK_NB) == 0) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::microseconds{500});
        }
        return false;
    }

    explicit File(fs::path dir) : dir_(std::move(dir)) {}

    [[nodiscard]] fs::path path(int index) const {
        return dir_ / (index == 0 ? std::string{"lol.log"} : std::format("lol.{}.log", index));
    }

    int reopen() {
        config::Fd fd{::open(path(0).c_str(), O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0666)};
        if (!fd) {
            return errno;
        }
        fd_ = std::move(fd);
        return 0;
    }

    // One line, in one write. The file can end inside a line (a write cut short by a full disk,
    // ours or another lol's): then a newline goes first.
    int write(std::string text) {
        // Another lol's write in progress looks the same, so look again once no one writes, or,
        // where someone always does, until a line has stopped growing. Never for long.
        auto torn = torn_at();
        for (int still = 0, looks = 0; torn != 0 && still < 3 && looks < 10; ++looks) {
            const bool alone = take(lock_.get(), LOCK_EX);
            const auto now = torn_at();
            still = now == torn ? still + 1 : 0;
            torn = now;
            if (alone) {
                break;
            }
        }
        if (torn != 0) {
            text.insert(0, 1, '\n');
        }
        const int err = write_all(text);
        if (err != 0 || !deleted()) {
            return err;
        }
        // Only possible without the lock: so many rotations since the check that the file is gone.
        const int reopened = reopen();
        return reopened != 0 ? reopened : write_all(text);
    }

    // The size of a file that ends inside a line; 0 for one that does not.
    [[nodiscard]] off_t torn_at() const {
        struct stat mine{};
        char last = '\n';
        const bool torn = ::fstat(fd_.get(), &mine) == 0 && mine.st_size > 0 &&
                          ::pread(fd_.get(), &last, 1, mine.st_size - 1) == 1 && last != '\n';
        return torn ? mine.st_size : 0;
    }

    [[nodiscard]] bool deleted() const {
        struct stat mine{};
        return ::fstat(fd_.get(), &mine) == 0 && mine.st_nlink == 0;
    }

    int write_all(std::string_view text) {
        while (!text.empty()) {
            const auto n = ::write(fd_.get(), text.data(), text.size());
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n <= 0) {
                return n < 0 ? errno : EIO;
            }
            text.remove_prefix(static_cast<std::size_t>(n));
        }
        return 0;
    }

    // Bytes in our file; nullopt when it is no longer lol.log, as another lol rotated it.
    [[nodiscard]] std::optional<std::size_t> active_size() const {
        struct stat mine{};
        struct stat current{};
        if (::fstat(fd_.get(), &mine) != 0 || ::stat(path(0).c_str(), &current) != 0 ||
            current.st_ino != mine.st_ino || current.st_dev != mine.st_dev) {
            return std::nullopt;
        }
        return static_cast<std::size_t>(mine.st_size);
    }

    [[nodiscard]] bool full(std::size_t bytes) {
        auto size = active_size();
        if (!size) {
            (void)reopen(); // when that fails, the line still goes to the file we hold
            size = active_size();
        }
        return size && *size > 0 && *size + bytes > kFileBytes;
    }

    // Keeps kFiles files of kFileBytes. While another lol is writing or rotating, or when a step
    // fails, the current file just grows: an oversized log is better than none.
    void rotate_before(std::size_t bytes) {
        if (!full(bytes)) {
            return;
        }
        if (::flock(lock_.get(), LOCK_EX | LOCK_NB) != 0) {
            (void)::flock(lock_.get(), LOCK_SH | LOCK_NB); // a failed upgrade drops the shared one
            (void)full(bytes);                             // so follow a rotation made in between
            return;
        }
        if (!full(bytes)) {
            return; // another lol rotated before we got the lock
        }
        std::error_code ignored; // a missing older file is the normal case
        for (int i = kFiles - 1; i > 0; --i) {
            fs::rename(path(i - 1), path(i), ignored);
        }
        (void)reopen();
    }

    fs::path dir_;
    config::Fd fd_;
    config::Fd lock_; // the directory, for flock
    std::size_t lost_ = 0;
    int why_ = 0;
};

using Scrubbers = std::vector<config::Scrubber>;

constexpr std::size_t kHeld = 64; // lines kept while no log is open, the newest

std::mutex g_mutex;
std::optional<File> g_file;                   // guarded by g_mutex
std::deque<std::string> g_held;               // guarded by g_mutex: "level line", unscrubbed
std::size_t g_dropped = 0;                    // guarded by g_mutex: held lines pushed out
std::shared_ptr<const Scrubbers> g_scrubbers; // guarded by g_mutex; replaced, never changed

// Every scrubber sees the original line: after another one's cut, a longer key that holds a
// shorter one would no longer be recognised.
std::string scrub(const Scrubbers& scrubbers, std::string_view line) {
    std::vector<config::Scrubber::Span> spans;
    for (const auto& scrubber : scrubbers) {
        const auto found = scrubber.find(line);
        spans.insert(spans.end(), found.spans.begin(), found.spans.end());
    }
    std::ranges::sort(spans, {}, &config::Scrubber::Span::begin);
    std::string out;
    std::size_t at = 0; // everything before it is written or redacted
    for (const auto& span : spans) {
        if (span.begin >= at) {
            out.append(line.substr(at, span.begin - at));
            out.append(config::kRedacted);
        }
        at = std::max(at, span.end);
    }
    out.append(line.substr(at));
    return out;
}

} // namespace

std::expected<void, std::string> open(const fs::path& dir, const config::Scrubber& scrubber) {
    const std::scoped_lock lock(g_mutex);
    if (!g_file) {
        if (const auto ec = config::create_private_dir(dir)) {
            return std::unexpected(std::format("cannot create {}: {}", dir.string(), ec.message()));
        }
        auto file = File::open(dir);
        if (!file) {
            return std::unexpected(
                std::format("cannot open the log in {}: {}", dir.string(), file.error()));
        }
        g_file = std::move(*file);
    }
    // Copies, and all of them: /resume opens a session beside the one that opened the log, and
    // either may outlive the other or still log the other's key.
    auto all = g_scrubbers ? *g_scrubbers : Scrubbers{};
    if (!std::ranges::contains(all, scrubber)) {
        all.push_back(scrubber);
        g_scrubbers = std::make_shared<const Scrubbers>(std::move(all));
    }
    if (g_dropped > 0) {
        g_file->append(
            std::format("warn {} earlier lines dropped before the log opened", g_dropped));
    }
    for (const auto& held : g_held) {
        g_file->append(scrub(*g_scrubbers, held));
    }
    g_held.clear();
    g_dropped = 0;
    return {};
}

void close() {
    const std::scoped_lock lock(g_mutex);
    g_file.reset();
    g_held.clear();
    g_dropped = 0;
    // Not the scrubbers: a line on its way may hold an old key and meet a new open().
}

void write(std::string_view level, std::string_view line) {
    std::shared_ptr<const Scrubbers> scrubbers;
    std::string text;
    // Scrubbed outside the lock, and again when a session added its keys meanwhile: once open()
    // has returned, none of them is written.
    for (;;) {
        {
            const std::scoped_lock lock(g_mutex);
            if (!g_file || !g_scrubbers) {
                // Kept for the open() to come, which scrubs it with the keys it brings.
                if (g_held.size() == kHeld) {
                    g_held.pop_front();
                    ++g_dropped;
                }
                g_held.push_back(std::format("{} {}", level, line));
                return;
            }
            if (scrubbers == g_scrubbers) {
                g_file->append(text);
                return;
            }
            scrubbers = g_scrubbers;
        }
        text = std::format("{} {}", level, scrub(*scrubbers, line));
    }
}

} // namespace lol::app::log
