#include "lol/agent/files.hpp"

#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <format>
#include <memory>
#include <system_error>

namespace lol::agent {

namespace {

struct FileCloser {
    void operator()(std::FILE* f) const noexcept { static_cast<void>(std::fclose(f)); }
};

using File = std::unique_ptr<std::FILE, FileCloser>;

std::string os_error(std::string_view what, const std::filesystem::path& path) {
    return std::format("{} {}: {}", what, path.string(), std::strerror(errno));
}

} // namespace

std::expected<std::string, std::string> read_text(const std::filesystem::path& path) {
    File f{std::fopen(path.c_str(), "rb")};
    if (!f) {
        return std::unexpected(os_error("cannot open", path));
    }
    std::string out;
    std::array<char, 16384> buf{};
    while (auto n = std::fread(buf.data(), 1, buf.size(), f.get())) {
        out.append(buf.data(), n);
    }
    if (std::ferror(f.get()) != 0) {
        return std::unexpected(os_error("cannot read", path));
    }
    return out;
}

std::expected<void, std::string> write_text(const std::filesystem::path& path,
                                            std::string_view content) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
        return std::unexpected(
            std::format("cannot create {}: {}", path.parent_path().string(), ec.message()));
    }
    auto tmp = path;
    tmp += std::format(".tmp{}", ::getpid());
    {
        File f{std::fopen(tmp.c_str(), "wb")};
        if (!f) {
            return std::unexpected(os_error("cannot create", tmp));
        }
        if (std::fwrite(content.data(), 1, content.size(), f.get()) != content.size() ||
            std::fflush(f.get()) != 0) {
            auto err = os_error("cannot write", tmp);
            std::filesystem::remove(tmp, ec);
            return std::unexpected(err);
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::error_code ignored;
        std::filesystem::remove(tmp, ignored);
        return std::unexpected(
            std::format("cannot rename onto {}: {}", path.string(), ec.message()));
    }
    return {};
}

std::uint64_t fnv1a(std::string_view data, std::uint64_t seed) {
    auto h = seed;
    for (auto c : data) {
        h ^= static_cast<unsigned char>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

} // namespace lol::agent
