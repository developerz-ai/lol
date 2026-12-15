#include "lol/config/project.hpp"

#include <cstdint>
#include <format>
#include <system_error>

namespace lol::config {

namespace fs = std::filesystem;

std::expected<fs::path, Error> repo_root(const fs::path& dir) {
    std::error_code ec;
    auto at = fs::weakly_canonical(fs::absolute(dir, ec), ec);
    if (ec) {
        return std::unexpected(
            Error{.code = Code::io,
                  .message = std::format("cannot resolve {}: {}", dir.string(), ec.message()),
                  .fix = {}});
    }
    while (true) {
        if (fs::exists(at / ".git", ec)) {
            return at;
        }
        if (!at.has_parent_path() || at.parent_path() == at) {
            break;
        }
        at = at.parent_path();
    }
    return std::unexpected(
        Error{.code = Code::not_a_repo,
              .message = std::format("{} is not in a git repository", dir.string()),
              .fix = "git init"});
}

std::string path_hash(const fs::path& path) {
    std::uint64_t hash = 0xcbf29ce484222325ULL;
    for (const char c : path.string()) {
        hash ^= static_cast<unsigned char>(c);
        hash *= 0x100000001b3ULL;
    }
    return std::format("{:016x}", hash);
}

std::expected<fs::path, Error> scratch_dir(const fs::path& root, const EnvLookup& env) {
    std::error_code ec;
    if (fs::is_directory(root / "tmp", ec)) {
        return root / "tmp" / "lol";
    }
    fs::path cache;
    if (auto xdg = env("XDG_CACHE_HOME")) {
        cache = *xdg;
    } else if (auto home = env("HOME")) {
        cache = fs::path{*home} / ".cache";
    } else {
        return std::unexpected(Error{.code = Code::missing_key,
                                     .message = "neither XDG_CACHE_HOME nor HOME is set",
                                     .fix = "export HOME=/path/to/your/home"});
    }
    return cache / "lol" / path_hash(root);
}

fs::path mcp_json(const fs::path& root) {
    return root / ".mcp.json";
}

} // namespace lol::config
