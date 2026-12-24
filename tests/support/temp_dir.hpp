#pragma once

// A fresh directory per test, removed with everything in it when the object dies. Shared by every
// module's tests; module-specific doubles live next to it as tests/support/<module>_fakes.hpp.

#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

namespace lol::test {

class TempDir {
public:
    // Creates <system temp>/lol-test-XXXXXX; throws std::filesystem::filesystem_error on failure,
    // which fails the calling test with the path and the errno.
    TempDir() {
        std::string pattern =
            (std::filesystem::canonical(std::filesystem::temp_directory_path()) / "lol-test-XXXXXX")
                .string(); // canonical: macOS's lies below a symlink, and lol gives real paths back
        if (::mkdtemp(pattern.data()) == nullptr) {
            throw std::filesystem::filesystem_error(
                "mkdtemp", pattern, std::error_code(errno, std::generic_category()));
        }
        path_ = pattern;
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    TempDir(TempDir&&) = delete;
    TempDir& operator=(TempDir&&) = delete;

    ~TempDir() {
        std::error_code ignored; // a destructor cannot report; the OS temp dir is the backstop
        std::filesystem::remove_all(path_, ignored);
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

    [[nodiscard]] std::filesystem::path operator/(const std::filesystem::path& rel) const {
        return path_ / rel;
    }

private:
    std::filesystem::path path_;
};

} // namespace lol::test
