#include "temp_dir.hpp"

#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <format>
#include <print>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

namespace lol::e2e {

TempDir::TempDir(std::string_view prefix, const std::filesystem::path& parent) {
    const char* set = std::getenv("TMPDIR"); // NOLINT(concurrency-mt-unsafe): tests never setenv
    const std::string base = !parent.empty()                  ? parent.string()
                             : set != nullptr && *set != '\0' ? std::string{set}
                                                              : "/tmp";
    std::string tmpl = std::format("{}/lol-e2e-{}-XXXXXX", base, prefix);
    if (::mkdtemp(tmpl.data()) == nullptr) {
        // Test setup boundary: a test without its temp dir cannot run, so this throws.
        throw std::system_error(errno, std::generic_category(), "mkdtemp " + tmpl);
    }
    path_ = std::filesystem::canonical(tmpl);
}

TempDir::~TempDir() {
    remove();
}

TempDir::TempDir(TempDir&& other) noexcept : path_(std::exchange(other.path_, {})) {
}

TempDir& TempDir::operator=(TempDir&& other) noexcept {
    if (this != &other) {
        remove();
        path_ = std::exchange(other.path_, {});
    }
    return *this;
}

void TempDir::remove() noexcept {
    if (path_.empty()) {
        return;
    }
    // A destructor cannot fail the test, so a leftover is reported loudly instead.
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
    if (ec) {
        std::println(stderr, "e2e: leftover temp dir {}: {}", path_.string(), ec.message());
    }
    path_.clear();
}

} // namespace lol::e2e
