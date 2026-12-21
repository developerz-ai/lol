#include "lol/store/paths.hpp"

#include "lol/config/scratchpad.hpp"

#include <cstdint>
#include <cstdlib>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace lol::store {

namespace fs = std::filesystem;

Result<Paths> Paths::from_env() {
    const char* home = std::getenv("HOME"); // NOLINT(concurrency-mt-unsafe): read once at startup
    if (home == nullptr || *home == '\0') {
        return fail(Code::io, "HOME is not set", "export HOME=/path/to/your/home");
    }
    Paths paths = under(home);
    const char* xdg = std::getenv("XDG_CACHE_HOME"); // NOLINT(concurrency-mt-unsafe)
    if (xdg != nullptr && *xdg != '\0') {
        paths.cache = fs::path(xdg) / "lol";
    }
    paths.scratchpads = config::scratchpads_root(config::process_env());
    return paths;
}

Paths Paths::under(const fs::path& home) {
    const auto tmp = (home / "tmp").string();
    return Paths{.home = home,
                 .cache = home / ".cache" / "lol",
                 .scratchpads = config::scratchpads_root(
                     [&tmp](std::string_view name) -> std::optional<std::string> {
                         return name == "TMPDIR" ? std::optional(tmp) : std::nullopt;
                     })};
}

fs::path Paths::scratch(const fs::path& repo_root) const {
    std::error_code ec;
    if (fs::is_directory(repo_root / "tmp", ec)) {
        return repo_root / "tmp" / "lol";
    }
    return cache / repo_hash(repo_root.string());
}

std::string repo_hash(std::string_view repo_root) {
    std::uint64_t hash = 0xcbf29ce484222325ULL;
    for (const char c : repo_root) {
        hash ^= static_cast<unsigned char>(c);
        hash *= 0x100000001b3ULL;
    }
    return std::format("{:016x}", hash);
}

} // namespace lol::store
