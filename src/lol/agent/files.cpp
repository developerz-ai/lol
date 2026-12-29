#include "lol/agent/files.hpp"

#include "lol/os/file.hpp"
#include "lol/tools/fs.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <format>
#include <system_error>
#include <utility>

namespace lol::agent {

namespace {

bool write_all(int fd, std::string_view data) {
    while (!data.empty()) {
        auto n = ::write(fd, data.data(), data.size());
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        data.remove_prefix(static_cast<std::size_t>(n));
    }
    return true;
}

std::string os_error(std::string_view what, const std::filesystem::path& path) {
    return std::format("{} {}: {}",
                       what,
                       path.string(),
                       std::error_code(errno, std::generic_category()).message());
}

// The real path of an open descriptor.
std::expected<std::filesystem::path, std::string> path_of(int fd) {
    std::error_code ec;
    auto p = os::path_of(fd, ec);
    if (ec) {
        return std::unexpected(ec.message());
    }
    return p;
}

} // namespace

std::expected<FileHead, ContainedError> read_head_inside(const std::filesystem::path& root,
                                                         const std::filesystem::path& rel,
                                                         std::size_t limit) {
    using K = ContainedError::Kind;
    const auto path = root / rel;
    tools::UniqueFd fd{::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK)};
    if (!fd) {
        const auto kind = errno == ENOENT || errno == ENOTDIR ? K::missing : K::io;
        return std::unexpected(ContainedError{kind, os_error("cannot open", path)});
    }
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0) {
        return std::unexpected(ContainedError{K::io, os_error("cannot stat", path)});
    }
    if (!S_ISREG(st.st_mode)) {
        return std::unexpected(
            ContainedError{K::missing, std::format("{} is not a regular file", path.string())});
    }
    // The check reads the open descriptor: what is read below is what was checked.
    auto real = path_of(fd.get());
    std::error_code ec;
    auto base = std::filesystem::canonical(root, ec);
    if (!real || ec) {
        return std::unexpected(ContainedError{K::io,
                                              std::format("cannot resolve {}: {}",
                                                          path.string(),
                                                          real ? ec.message() : real.error())});
    }
    auto inside = real->lexically_relative(base);
    if (inside.empty() || *inside.begin() == "..") {
        return std::unexpected(ContainedError{
            K::outside, std::format("{} resolves outside {}", rel.string(), root.string())});
    }
    FileHead head;
    head.size = static_cast<std::uintmax_t>(st.st_size);
    head.text.resize(static_cast<std::size_t>(std::min<std::uintmax_t>(head.size, limit)));
    std::size_t got = 0;
    while (got < head.text.size()) {
        auto n = ::read(fd.get(), head.text.data() + got, head.text.size() - got);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            return std::unexpected(ContainedError{K::io, os_error("cannot read", path)});
        }
        if (n == 0) {
            break;
        }
        got += static_cast<std::size_t>(n);
    }
    head.text.resize(got);
    return head;
}

std::expected<std::filesystem::path, std::string>
create_private_unique(const std::filesystem::path& root,
                      const std::filesystem::path& rel_dir,
                      std::string_view stem,
                      std::string_view text) {
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    if (ec) {
        return std::unexpected(std::format("cannot create {}: {}", root.string(), ec.message()));
    }
    tools::UniqueFd dir{::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (!dir) {
        return std::unexpected(os_error("cannot open", root));
    }
    auto at = root;
    for (const auto& part : rel_dir) {
        const auto name = part.string();
        if (name.empty() || name == ".") {
            continue;
        }
        at /= part;
        if (name == "..") {
            return std::unexpected(std::format("{}: `..` is not allowed", at.string()));
        }
        if (::mkdirat(dir.get(), name.c_str(), 0700) != 0 && errno != EEXIST) {
            return std::unexpected(os_error("cannot create", at));
        }
        tools::UniqueFd next{
            ::openat(dir.get(), name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
        if (!next) {
            if (errno == ELOOP || errno == ENOTDIR) {
                return std::unexpected(
                    std::format("{} is a symlink or not a directory; refusing to write through it",
                                at.string()));
            }
            return std::unexpected(os_error("cannot open", at));
        }
        dir = std::move(next);
    }
    for (unsigned n = 1; n < 100000; ++n) {
        const auto name = std::format("{}-{}.txt", stem, n);
        tools::UniqueFd fd{::openat(
            dir.get(), name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600)};
        if (!fd) {
            if (errno == EEXIST) {
                continue;
            }
            return std::unexpected(os_error("cannot create", at / name));
        }
        // 0600 whatever the umask: a spill can hold output read from a private file.
        if (::fchmod(fd.get(), 0600) != 0 || !write_all(fd.get(), text) ||
            ::close(fd.release()) != 0) {
            const auto err = os_error("cannot write", at / name);
            static_cast<void>(::unlinkat(dir.get(), name.c_str(), 0)); // already failing
            return std::unexpected(err);
        }
        return at / name;
    }
    return std::unexpected(std::format("no free name for {} in {}", stem, at.string()));
}

std::uint64_t fnv1a(std::string_view data, std::uint64_t seed) {
    auto h = seed;
    for (auto c : data) {
        h ^= static_cast<unsigned char>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

std::uint64_t mix(std::uint64_t value, std::uint64_t hash) {
    std::array<char, 20> digits{};
    const auto end = std::to_chars(digits.begin(), digits.end(), value).ptr;
    return fnv1a(std::string_view(digits.data(), static_cast<std::size_t>(end - digits.data())),
                 hash);
}

std::uint64_t entry_fingerprint(const std::filesystem::path& path) {
    tools::UniqueFd fd{
        ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK | O_NOFOLLOW)};
    if (!fd) {
        const int err = errno;
        if (err == ENOENT) {
            return 0;
        }
        std::error_code ec;
        if (std::filesystem::is_symlink(std::filesystem::symlink_status(path, ec))) {
            const auto target = std::filesystem::read_symlink(path, ec);
            return fnv1a("link:" + (ec ? std::string{} : target.string()));
        }
        return fnv1a(std::format("unreadable:{}", err));
    }
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0) {
        return fnv1a("unreadable");
    }
    if (!S_ISREG(st.st_mode)) {
        return fnv1a(std::format("type:{}", st.st_mode & S_IFMT));
    }
    std::array<char, std::size_t{64} * 1024> buf{};
    auto h = fnv1a("file:");
    for (;;) {
        const auto n = ::read(fd.get(), buf.data(), buf.size());
        if (n == 0) {
            return h;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return fnv1a("unreadable");
        }
        h = fnv1a(std::string_view(buf.data(), static_cast<std::size_t>(n)), h);
    }
}

std::string_view trim_chars(std::string_view s, std::string_view chars) {
    while (!s.empty() && chars.contains(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && chars.contains(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

std::string_view trim(std::string_view s) {
    return trim_chars(s, " \t\r\n");
}

std::string_view next_piece(std::string_view& rest, char sep) {
    const auto end = rest.find(sep);
    const auto piece = rest.substr(0, end);
    rest.remove_prefix(end == std::string_view::npos ? rest.size() : end + 1);
    return piece;
}

} // namespace lol::agent
