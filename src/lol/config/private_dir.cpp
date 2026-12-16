#include "lol/config/private_dir.hpp"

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
        if (::mkdir(at.c_str(), 0700) != 0) {
            const auto error = last_error();
            // Another lol that starts now may have been first.
            if (error != std::errc::file_exists || !fs::is_directory(at, ec)) {
                return error;
            }
        }
    }
    return {};
}

std::error_code close_to_others(const fs::path& dir) {
    struct stat st{};
    if (::stat(dir.c_str(), &st) != 0) {
        return errno == ENOENT ? std::error_code{} : last_error();
    }
    if ((st.st_mode & 077) == 0) {
        return {};
    }
    if (st.st_uid != ::geteuid()) {
        return std::make_error_code(std::errc::operation_not_permitted);
    }
    return ::chmod(dir.c_str(), 0700) == 0 ? std::error_code{} : last_error();
}

} // namespace lol::config
