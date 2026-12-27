#pragma once

#include <filesystem>
#include <string_view>

namespace lol::e2e {

// A fresh directory under $TMPDIR (else /tmp) or in `parent`, removed with everything in it by the
// destructor.
class TempDir {
public:
    explicit TempDir(std::string_view prefix, const std::filesystem::path& parent = {});
    ~TempDir();
    TempDir(TempDir&& other) noexcept;
    TempDir& operator=(TempDir&& other) noexcept;
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

private:
    void remove() noexcept;

    std::filesystem::path path_;
};

} // namespace lol::e2e
