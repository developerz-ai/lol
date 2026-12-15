#pragma once

// What the undo tool restores from: the private snapshot store (contracts § 12, store slice).
// The app adapts store::Snapshots to this; tests use a fake.

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <filesystem>
#include <string>
#include <vector>

namespace lol::tools {

class Snapshots {
public:
    Snapshots() = default;
    Snapshots(const Snapshots&) = delete;
    Snapshots& operator=(const Snapshots&) = delete;
    Snapshots(Snapshots&&) = delete;
    Snapshots& operator=(Snapshots&&) = delete;
    virtual ~Snapshots() = default;

    // Restores the files the last `steps` tool steps changed; returns the restored paths.
    [[nodiscard]] virtual boost::asio::awaitable<
        std::expected<std::vector<std::filesystem::path>, std::string>>
    restore(int steps) = 0;
};

} // namespace lol::tools
