#include "lol/app/log.hpp"

#include "lol/config/fd.hpp"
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
#include <memory>
#include <mutex>
#include <optional>
#include <system_error>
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
        return file;
    }

    // A line that cannot be written (a full disk) is dropped: there is nowhere to report it but
    // the log. Once a line fits again, a note after it says how many are missing before it, and
    // why; it comes second so it never takes the room the line needed.
    void append(std::string_view line) {
        const auto text = std::format("{}{}\n", prefix(), line);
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
    explicit File(fs::path dir) : dir_(std::move(dir)) {}

    [[nodiscard]] fs::path path(int index) const {
        return dir_ / (index == 0 ? std::string{"lol.log"} : std::format("lol.{}.log", index));
    }

    int reopen() {
        config::Fd fd{::open(path(0).c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0666)};
        if (!fd) {
            return errno;
        }
        fd_ = std::move(fd);
        return 0;
    }

    int write(std::string_view text) {
        if (torn_) { // the last write stopped inside a line
            const int err = write_all("\n");
            if (err != 0) {
                return err;
            }
            torn_ = false;
        }
        return write_all(text);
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
            torn_ = !text.empty();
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

    // Keeps kFiles files of kFileBytes. One lol rotates at a time, under a lock on the directory;
    // nobody waits for it, as a stopped holder would stop every lol. Without the lock, or when a
    // step fails, the current file just grows: an oversized log is better than none.
    void rotate_before(std::size_t bytes) {
        if (!full(bytes)) {
            return;
        }
        const config::Fd lock{::open(dir_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
        if (!lock || ::flock(lock.get(), LOCK_EX | LOCK_NB) != 0 || !full(bytes)) {
            return; // the last check: another lol may have rotated before we got the lock
        }
        std::error_code ignored; // a missing older file is the normal case
        for (int i = kFiles - 1; i > 0; --i) {
            fs::rename(path(i - 1), path(i), ignored);
        }
        (void)reopen();
    }

    fs::path dir_;
    config::Fd fd_;
    bool torn_ = false;
    std::size_t lost_ = 0;
    int why_ = 0;
};

using Scrubbers = std::vector<config::Scrubber>;

std::mutex g_mutex;
std::optional<File> g_file;                   // guarded by g_mutex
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
        std::error_code ec;
        fs::create_directories(dir, ec);
        if (ec) {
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
    return {};
}

void close() {
    const std::scoped_lock lock(g_mutex);
    g_file.reset();
    g_scrubbers.reset();
}

void write(std::string_view level, std::string_view line) {
    std::shared_ptr<const Scrubbers> scrubbers;
    {
        const std::scoped_lock lock(g_mutex);
        scrubbers = g_scrubbers;
    }
    if (!scrubbers) {
        return;
    }
    const auto text = std::format("{} {}", level, scrub(*scrubbers, line)); // not under the lock
    const std::scoped_lock lock(g_mutex);
    if (g_file) {
        g_file->append(text);
    }
}

} // namespace lol::app::log
