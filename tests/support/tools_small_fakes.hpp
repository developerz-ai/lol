#pragma once

// Doubles for the tools' small seams: the skill tool's collaborator, the clock silence is measured
// with, and the flush of a whole file system.

#include "lol/tools/skill.hpp"

#include <sys/stat.h>

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace lol::test {

// The clock a job measures silence with (JobSpec::clock, BashOptions::clock): it stands still
// until the test moves it, so a command that starts slowly is never silent and no window is waited
// out. For jobs that run on the test's own thread.
class FakeSteadyClock {
public:
    void advance(std::chrono::milliseconds by) { now_ += by; }

    // How often it was read. With no output coming, only the job's silence watchdog reads it: one
    // more read after advance() is the watchdog's verdict on the new time.
    [[nodiscard]] std::size_t reads() const noexcept { return reads_; }

    [[nodiscard]] std::function<std::chrono::steady_clock::time_point()> fn() {
        return [this] {
            ++reads_;
            return now_;
        };
    }

private:
    std::chrono::steady_clock::time_point now_ = std::chrono::steady_clock::now();
    std::size_t reads_ = 0;
};

// tools::SyncFs that records what it was asked to flush (the inode behind the descriptor, 0 for
// "every file system") and answers with `error` (an errno; 0: done). The real one waits for every
// dirty page on the disk, other processes' too. Pass it by std::ref.
struct FakeSyncFs {
    int error = 0;
    std::vector<ino_t> flushed{};

    int operator()(int fd) {
        struct stat st{};
        if (fd >= 0 && ::fstat(fd, &st) != 0) {
            return -1; // a closed descriptor is the caller's bug: it shows as a failed write
        }
        flushed.push_back(st.st_ino);
        errno = error;
        return error == 0 ? 0 : -1;
    }
};

class FakeSkills final : public tools::SkillSource {
public:
    void add(std::string name, std::string text, std::filesystem::path dir = {}) {
        skills_[std::move(name)] = tools::SkillBody{.text = std::move(text), .dir = std::move(dir)};
    }

    [[nodiscard]] std::optional<tools::SkillBody> find(std::string_view name) const override {
        const auto it = skills_.find(std::string(name));
        return it == skills_.end() ? std::nullopt : std::optional(it->second);
    }

    [[nodiscard]] std::vector<std::string> names() const override {
        std::vector<std::string> out;
        out.reserve(skills_.size());
        for (const auto& [n, unused] : skills_) {
            out.push_back(n);
        }
        return out;
    }

private:
    std::map<std::string, tools::SkillBody> skills_;
};

} // namespace lol::test
