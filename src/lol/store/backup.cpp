#include "lol/store/backup.hpp"

#include <sqlite3.h>

#include <array>
#include <cstddef>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>

namespace lol::store {

namespace fs = std::filesystem;

namespace {

struct Close {
    void operator()(sqlite3* db) const noexcept { sqlite3_close_v2(db); }
};

using Connection = std::unique_ptr<sqlite3, Close>;

// The file a copy is written to, gone unless it became the copy.
class Part {
public:
    explicit Part(fs::path path) : path_(std::move(path)) { remove(); }

    Part(const Part&) = delete;
    Part& operator=(const Part&) = delete;
    Part(Part&&) = delete;
    Part& operator=(Part&&) = delete;

    ~Part() { remove(); }

    [[nodiscard]] const fs::path& path() const { return path_; }

private:
    void remove() const noexcept {
        std::error_code gone_already;
        fs::remove(path_, gone_already);
    }

    fs::path path_;
};

std::unexpected<Error> refused(const fs::path& file, int code) {
    const bool locked = (code & 0xff) == SQLITE_BUSY || (code & 0xff) == SQLITE_LOCKED;
    return fail(locked ? Code::busy : Code::sqlite,
                locked ? std::format("{} is locked by another program", file.string())
                       : std::format("{}: {}", file.string(), sqlite3_errstr(code)));
}

// A `-wal` database that no program has open has no `-wal` file. Opened the usual way it would get
// one, and a `-shm`, in the user's directory.
bool at_rest(const fs::path& file) {
    constexpr std::size_t kReadVersion = 19;
    constexpr char kWal = 2;
    std::array<char, kReadVersion + 1> head{};
    std::ifstream in(file, std::ios::binary);
    in.read(head.data(), head.size());
    std::error_code error;
    return in && head[kReadVersion] == kWal && !fs::exists(file.string() + "-wal", error);
}

// `file` as SQLite's URI: `?`, `#` and `%` in a name are part of it.
std::string uri(const fs::path& file, std::string_view how) {
    std::string out = "file:";
    for (const char c : file.string()) {
        out += c == '?' || c == '#' || c == '%'
                   ? std::format("%{:02x}", static_cast<unsigned char>(c))
                   : std::string(1, c);
    }
    return out + "?mode=ro" + std::string{how};
}

int open(const std::string& name, int flags, Connection& out) {
    sqlite3* raw = nullptr;
    const int code = sqlite3_open_v2(name.c_str(), &raw, flags, nullptr);
    out.reset(raw); // SQLite hands one over even when it failed
    return code;
}

} // namespace

Result<void> back_up(const fs::path& from, const fs::path& to, std::chrono::milliseconds wait) {
    const Part part(to.string() + ".part");
    {
        Connection source;
        Connection copy;
        if (const int code = open(uri(from, at_rest(from) ? "&immutable=1" : ""),
                                  SQLITE_OPEN_READONLY | SQLITE_OPEN_URI,
                                  source);
            code != SQLITE_OK) {
            return refused(from, code);
        }
        // The last one to close a database tidies its `-wal` away: that is its owner's to do.
        sqlite3_db_config(source.get(), SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, nullptr);
        sqlite3_busy_timeout(source.get(), static_cast<int>(wait.count()));
        if (const int code =
                open(part.path().string(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, copy);
            code != SQLITE_OK) {
            return refused(part.path(), code);
        }
        auto* const backup = sqlite3_backup_init(copy.get(), "main", source.get(), "main");
        if (backup == nullptr) {
            return refused(part.path(), sqlite3_errcode(copy.get()));
        }
        sqlite3_backup_step(backup, -1); // all of it, under one read lock
        if (const int code = sqlite3_backup_finish(backup); code != SQLITE_OK) {
            return refused(from, code);
        }
    }
    std::error_code error;
    fs::rename(part.path(), to, error);
    if (error) {
        return fail(Code::io, std::format("{}: {}", to.string(), error.message()));
    }
    return {};
}

} // namespace lol::store
