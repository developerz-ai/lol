#pragma once

#include "lol/update/error.hpp"

#include <chrono>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace lol::update {

// The real path of the running binary (symlinks resolved).
[[nodiscard]] std::expected<std::filesystem::path, Error> current_exe();

// The package manager that owns `exe`, when it lives under one's prefix: updating it in place
// would fight that manager, so `lol update` refuses.
[[nodiscard]] std::optional<std::string_view> package_manager_of(const std::filesystem::path& exe);

// Whether a new binary can take the place of `exe`, asked before anything is downloaded. The fix of
// the answer is a command that works as it stands.
[[nodiscard]] std::expected<void, Error> check_writable(const std::filesystem::path& exe);

// Removes the stage files in `dir` that a killed `lol update` left (kill -9, power loss). One whose
// writer still runs is another update in flight and stays.
void remove_stale_stages(const std::filesystem::path& dir);

// A new binary written next to the one it replaces (`<dir>/.lol.update.<pid>`, same filesystem,
// so the final rename is atomic). Mode 0755 and fsynced before anything runs it. The destructor
// removes the file unless commit() moved it into place, so no failure path leaves it behind.
class StagedBinary {
public:
    [[nodiscard]] static std::expected<StagedBinary, Error> write(const std::filesystem::path& dir,
                                                                  std::string_view contents);

    StagedBinary(StagedBinary&& other) noexcept;
    StagedBinary& operator=(StagedBinary&&) = delete;
    StagedBinary(const StagedBinary&) = delete;
    StagedBinary& operator=(const StagedBinary&) = delete;
    ~StagedBinary();

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

    // rename(2) over `target`; an error means that the old binary is still in place.
    [[nodiscard]] std::expected<void, Error> commit(const std::filesystem::path& target);

private:
    explicit StagedBinary(std::filesystem::path path) : path_(std::move(path)) {}

    std::filesystem::path path_; // empty once committed or moved from
};

// Runs `<binary> --version` and checks it prints exactly `lol <version>`. A binary that hangs
// past `timeout` is killed. Proves the download runs on this machine before it replaces lol.
[[nodiscard]] std::expected<void, Error> smoke_test(const std::filesystem::path& binary,
                                                    std::string_view version,
                                                    std::chrono::milliseconds timeout);

} // namespace lol::update
