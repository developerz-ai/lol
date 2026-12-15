#pragma once

#include "lol/store/error.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace lol::store {

struct Output {
    int exit_code = 0;
    std::string out;
    std::string err;
};

// The seam through which the store runs git and gh (snapshots, maintenance). Production uses
// SystemRunner; tests wrap it to fake gh, so no test touches the network.
class Runner {
public:
    Runner() = default;
    Runner(const Runner&) = delete;
    Runner& operator=(const Runner&) = delete;
    Runner(Runner&&) = delete;
    Runner& operator=(Runner&&) = delete;
    virtual ~Runner() = default;

    // Runs argv[0] (looked up on PATH) in `cwd` with stdin = /dev/null and a non-interactive
    // environment. A non-zero exit is an Output, not an error; failing to start is an error.
    [[nodiscard]] virtual Result<Output> run(const std::vector<std::string>& argv,
                                             const std::filesystem::path& cwd) = 0;
};

class SystemRunner final : public Runner {
public:
    [[nodiscard]] Result<Output> run(const std::vector<std::string>& argv,
                                     const std::filesystem::path& cwd) override;
};

// run() that turns a non-zero exit into Code::command carrying the command's stderr.
[[nodiscard]] Result<Output>
run_checked(Runner& runner, const std::vector<std::string>& argv, const std::filesystem::path& cwd);

} // namespace lol::store
