#include "lol/config/private_dir.hpp"

#include "lol/config/fd.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <format>
#include <ranges>
#include <vector>

namespace lol::config {

namespace fs = std::filesystem;

namespace {

std::error_code last_error() {
    return {errno, std::generic_category()};
}

} // namespace

std::error_code create_private_dir(const fs::path& dir) {
    std::vector<fs::path> missing;
    std::error_code ec;
    for (fs::path at = dir; !at.empty() && !fs::is_directory(at, ec); at = at.parent_path()) {
        missing.push_back(at);
        if (at == at.parent_path()) {
            break;
        }
    }
    for (const auto& at : std::views::reverse(missing)) {
        if (::mkdir(at.c_str(), 0700) == 0) {
            // The umask may have taken bits from the owner; this can only give them back.
            if (::chmod(at.c_str(), 0700) != 0) {
                return last_error();
            }
            continue;
        }
        const auto error = last_error();
        if (error != std::errc::file_exists) {
            return error;
        }
        if (!fs::is_directory(at, ec)) { // else another lol that starts now was first
            return std::make_error_code(std::errc::not_a_directory);
        }
    }
    return {};
}

std::error_code close_to_others(const fs::path& dir) {
    // Through one descriptor: what is checked is what is changed, and never a file or a device.
    // O_PATH, because a directory its owner cannot list can still be open to others.
    const Fd fd{::open(dir.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC)};
    if (!fd) {
        return errno == ENOENT ? std::error_code{} : last_error();
    }
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0) {
        return last_error();
    }
    if ((st.st_mode & 077) == 0) {
        return {};
    }
    if (st.st_uid != ::geteuid()) {
        return std::make_error_code(std::errc::operation_not_permitted);
    }
    // fchmod refuses an O_PATH descriptor; its name in /proc is the same directory.
    const auto self = std::format("/proc/self/fd/{}", fd.get());
    return ::chmod(self.c_str(), 0700) == 0 ? std::error_code{} : last_error();
}

} // namespace lol::config
