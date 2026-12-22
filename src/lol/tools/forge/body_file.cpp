#include "lol/tools/forge/body_file.hpp"

#include "lol/tools/fs.hpp"

#include <unistd.h>

#include <atomic>
#include <format>
#include <system_error>
#include <utility>

namespace lol::tools::forge {

std::expected<BodyFile, std::string> BodyFile::write(const std::filesystem::path& scratch,
                                                     std::string_view text) {
    const auto dir = scratch / "gh";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        return std::unexpected(std::format("{}: {}", dir.string(), ec.message()));
    }
    // Never named by the call id: some providers number ids per answer, and subagents share the
    // scratch dir, so two calls could write one file and post each other's text.
    static std::atomic<unsigned> seq{0};
    BodyFile file(dir / std::format("body-{}-{}", ::getpid(), ++seq));
    if (auto w = write_private(file.path(), text); !w) {
        return std::unexpected(w.error());
    }
    return file;
}

BodyFile::BodyFile(BodyFile&& other) noexcept : path_(std::exchange(other.path_, {})) {
}

BodyFile::~BodyFile() {
    if (!path_.empty()) {
        std::error_code ec; // our own temp file; a failed unlink changes nothing for the text
        std::filesystem::remove(path_, ec);
    }
}

} // namespace lol::tools::forge
