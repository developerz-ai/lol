#pragma once

// Text on its way to GitHub, in a private file of its own that gh reads: never on a command line.

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

namespace lol::tools::forge {

// Removed on every exit path.
class BodyFile {
public:
    // In <scratch>/gh/, a name nobody else has.
    [[nodiscard]] static std::expected<BodyFile, std::string>
    write(const std::filesystem::path& scratch, std::string_view text);

    BodyFile(const BodyFile&) = delete;
    BodyFile& operator=(const BodyFile&) = delete;
    BodyFile(BodyFile&& other) noexcept;
    BodyFile& operator=(BodyFile&&) = delete;
    ~BodyFile();

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

private:
    explicit BodyFile(std::filesystem::path path) : path_(std::move(path)) {}

    std::filesystem::path path_; // empty: moved from
};

} // namespace lol::tools::forge
