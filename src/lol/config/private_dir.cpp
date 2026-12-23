#include "lol/config/private_dir.hpp"

#include "lol/os/file.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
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
    // What is checked is what is changed, and never a file or a device.
    const os::HeldDir held{dir};
    if (held.error() != 0) {
        return held.error() == ENOENT ? std::error_code{}
                                      : std::error_code{held.error(), std::generic_category()};
    }
    if ((held.stat().st_mode & 077) == 0) {
        return {};
    }
    if (held.stat().st_uid != ::geteuid()) {
        return std::make_error_code(std::errc::operation_not_permitted);
    }
    return held.chmod(0700);
}

} // namespace lol::config
