#include "lol/app/log.hpp"

#include "lol/config/fd.hpp"
#include "lol/config/scrub.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <memory>
#include <mutex>
#include <optional>
#include <system_error>
#include <utility>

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
    // the log, so the next line that fits says how many are missing, and why.
    void append(std::string_view line) {
        std::string text;
        if (lost_ > 0) {
            text = std::format("{}warn {} log lines lost: {}\n", prefix(), lost_, errno_text(why_));
        }
        text += std::format("{}{}\n", prefix(), line);
        rotate_before(text.size());
        if (const int err = write(text); err != 0) {
            ++lost_;
            why_ = err;
            return;
        }
        lost_ = 0;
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

    // Keeps kFiles files of kFileBytes. When a step fails the current file just grows: an
    // oversized log is better than none.
    void rotate_before(std::size_t bytes) {
        struct stat mine{};
        if (::fstat(fd_.get(), &mine) != 0 || mine.st_size == 0 ||
            static_cast<std::size_t>(mine.st_size) + bytes <= kFileBytes) {
            return;
        }
        struct stat current{};
        const bool still_ours = ::stat(path(0).c_str(), &current) == 0 &&
                                current.st_ino == mine.st_ino && current.st_dev == mine.st_dev;
        if (still_ours) {            // else another lol rotated it already: only follow
            std::error_code ignored; // a missing older file is the normal case
            for (int i = kFiles - 1; i > 0; --i) {
                fs::rename(path(i - 1), path(i), ignored);
            }
        }
        (void)reopen();
    }

    fs::path dir_;
    config::Fd fd_;
    bool torn_ = false;
    std::size_t lost_ = 0;
    int why_ = 0;
};

std::mutex g_mutex;
std::optional<File> g_file;                         // guarded by g_mutex
std::shared_ptr<const config::Scrubber> g_scrubber; // guarded by g_mutex

} // namespace

std::expected<void, std::string> open(const fs::path& dir, const config::Scrubber& scrubber) {
    // A copy: /resume opens a session beside the one that opened the log, and outlives it.
    auto copy = std::make_shared<const config::Scrubber>(scrubber);
    const std::lock_guard lock(g_mutex);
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
    g_scrubber = std::move(copy);
    return {};
}

void close() {
    const std::lock_guard lock(g_mutex);
    g_file.reset();
    g_scrubber.reset();
}

void write(std::string_view level, std::string_view line) {
    std::shared_ptr<const config::Scrubber> scrubber;
    {
        const std::lock_guard lock(g_mutex);
        scrubber = g_scrubber;
    }
    if (!scrubber) {
        return;
    }
    const auto text = std::format("{} {}", level, scrubber->scrub(line)); // not under the lock
    const std::lock_guard lock(g_mutex);
    if (g_file) {
        g_file->append(text);
    }
}

} // namespace lol::app::log
