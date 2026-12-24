#include "lol/store/backup.hpp"

#include "lol/config/fd.hpp"

#include <fcntl.h>
#include <sqlite3.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

namespace lol::store {

namespace fs = std::filesystem;

namespace {

struct Close {
    void operator()(sqlite3* db) const noexcept { sqlite3_close_v2(db); }
};

using Connection = std::unique_ptr<sqlite3, Close>;

// The file a copy is written to, gone with what SQLite puts beside it unless it became the copy.
class Part {
public:
    explicit Part(fs::path path) : path_(std::move(path)) { remove(); }

    Part(const Part&) = delete;
    Part& operator=(const Part&) = delete;
    Part(Part&&) = delete;
    Part& operator=(Part&&) = delete;

    ~Part() { remove(); }

    [[nodiscard]] const fs::path& path() const { return path_; }

    void remove() const noexcept {
        for (const auto* const beside : {"", "-wal", "-shm"}) {
            std::error_code gone_already;
            fs::remove(fs::path{path_} += beside, gone_already);
        }
    }

private:
    fs::path path_;
};

std::unexpected<Error> refused(const fs::path& file, int code) {
    const bool locked = (code & 0xff) == SQLITE_BUSY || (code & 0xff) == SQLITE_LOCKED;
    return fail(locked ? Code::busy : Code::sqlite,
                locked ? std::format("{} is locked by another program", file.string())
                       : std::format("{}: {}", file.string(), sqlite3_errstr(code)));
}

// How a database and its `-wal` lie on the disk. The same twice: nobody wrote to it in between.
// (SQLite's change counter would not tell: in WAL mode it need not count.)
struct Seen {
    using File = std::pair<std::uintmax_t, fs::file_time_type>;

    File file;
    File wal;
    bool open = false; // a program that has it open in WAL mode keeps a `-shm` beside it

    bool operator==(const Seen&) const = default;
};

Seen seen(const fs::path& file) {
    const auto one = [](const std::string& name) {
        std::error_code gone;
        const auto size = fs::file_size(name, gone);
        return Seen::File{size, fs::last_write_time(name, gone)};
    };
    std::error_code error;
    return {.file = one(file.string()),
            .wal = one(file.string() + "-wal"),
            .open = fs::exists(file.string() + "-shm", error)};
}

bool in_wal_mode(const fs::path& file) {
    constexpr std::size_t kReadVersion = 19;
    constexpr char kWal = 2;
    std::array<char, kReadVersion + 1> head{};
    std::ifstream in(file, std::ios::binary);
    in.read(head.data(), head.size());
    return in && head[kReadVersion] == kWal;
}

// `file` as SQLite's URI: `?`, `#` and `%` in a name are part of it.
std::string uri(const fs::path& file) {
    std::string out = "file:";
    for (const char c : file.string()) {
        out += c == '?' || c == '#' || c == '%'
                   ? std::format("%{:02x}", static_cast<unsigned char>(c))
                   : std::string(1, c);
    }
    return out + "?mode=ro";
}

int open(const std::string& name, int flags, Connection& out) {
    sqlite3* raw = nullptr;
    const int code = sqlite3_open_v2(name.c_str(), &raw, flags, nullptr);
    out.reset(raw); // SQLite hands one over even when it failed
    return code;
}

int run(const Connection& db, const char* sql) {
    return sqlite3_exec(db.get(), sql, nullptr, nullptr, nullptr);
}

// Through SQLite, whose locks keep it whole while others use it.
Result<void> copy_shared(const fs::path& from, const fs::path& to, std::chrono::milliseconds wait) {
    Connection source;
    Connection copy;
    if (const int code = open(uri(from), SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, source);
        code != SQLITE_OK) {
        return refused(from, code);
    }
    // The last one to close a database tidies its `-wal` away: that is its owner's to do.
    sqlite3_db_config(source.get(), SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, nullptr);
    sqlite3_busy_timeout(source.get(), static_cast<int>(wait.count()));
    if (const int code = open(to.string(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, copy);
        code != SQLITE_OK) {
        return refused(to, code);
    }
    // Half a copy is thrown away: no journal for it, and one fsync at the end.
    if (const int code = run(copy, "PRAGMA journal_mode=OFF; PRAGMA synchronous=OFF");
        code != SQLITE_OK) {
        return refused(to, code);
    }
    auto* const backup = sqlite3_backup_init(copy.get(), "main", source.get(), "main");
    if (backup == nullptr) {
        return refused(to, sqlite3_errcode(copy.get()));
    }
    sqlite3_backup_step(backup, -1); // all of it, under one read lock
    if (const int code = sqlite3_backup_finish(backup); code != SQLITE_OK) {
        return refused(from, code);
    }
    return {};
}

// The files as they lie there, for a database in WAL mode that nobody has open: SQLite would make
// a `-shm` in the user's directory to read it, which another program may be using by the time it
// could be taken away. Whether somebody wrote meanwhile is for the caller to see.
Result<void> copy_files(const fs::path& from, const fs::path& to) {
    std::error_code error;
    fs::copy_file(from, to, error);
    if (!error) {
        fs::permissions(to, fs::perms::owner_read | fs::perms::owner_write, error);
    }
    std::error_code none;
    if (const auto wal = from.string() + "-wal"; !error && fs::exists(wal, none)) {
        fs::copy_file(wal, to.string() + "-wal", error);
    }
    if (error) {
        return fail(Code::io, std::format("{}: {}", from.string(), error.message()));
    }
    // What its `-wal` holds goes into the copy; closed, it is one file.
    Connection copy;
    int code = open(to.string(), SQLITE_OPEN_READWRITE, copy);
    if (code == SQLITE_OK) {
        code = run(copy, "PRAGMA synchronous=OFF; PRAGMA wal_checkpoint(TRUNCATE)");
    }
    if (code != SQLITE_OK) {
        return refused(from, code);
    }
    return {};
}

std::error_code to_disk(const fs::path& file) {
    const config::Fd fd{::open(file.c_str(), O_RDONLY | O_CLOEXEC)};
    return fd && ::fsync(fd.get()) == 0 ? std::error_code{}
                                        : std::error_code{errno, std::generic_category()};
}

} // namespace

Result<void> back_up(const fs::path& from, const fs::path& to, std::chrono::milliseconds wait) {
    constexpr std::chrono::milliseconds kAgain{5};
    const Part part(to.string() + ".part");
    const auto until = std::chrono::steady_clock::now() + wait;
    for (;;) {
        const auto before = seen(from);
        const bool alone = !before.open && in_wal_mode(from);
        const auto copied =
            alone ? copy_files(from, part.path()) : copy_shared(from, part.path(), wait);
        if (!alone || seen(from) == before) {
            if (!copied) {
                return copied;
            }
            break;
        }
        if (std::chrono::steady_clock::now() >= until) {
            return fail(Code::busy, std::format("{} is written to all the time", from.string()));
        }
        part.remove();
        std::this_thread::sleep_for(kAgain);
    }
    auto error = to_disk(part.path());
    if (!error) {
        fs::rename(part.path(), to, error);
    }
    if (error) {
        return fail(Code::io, std::format("{}: {}", to.string(), error.message()));
    }
    return {};
}

} // namespace lol::store
