#pragma once

// Doubles for the tools' small seams: the skill tool's collaborator, the clock silence is measured
// with, and the flush of a whole file system. And a file read to its end, as a model does it.

#include "lol/tools/builtin.hpp"
#include "lol/tools/skill.hpp"

#include "support/tools_fakes.hpp"
#include <sys/stat.h>

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::test {

// Reads a file page by page, each from where the last one said to go on. How many pages it took.
inline int read_to_end(ToolHarness& h, std::string_view path) {
    constexpr std::string_view kMore = "\n… more lines follow; continue with offset=";
    constexpr std::int64_t kAny = 1'000'000'000; // as many lines as a page has room for
    int pages = 0;
    for (std::int64_t offset = 1; offset != 0; ++pages) {
        const auto page =
            h.call(tools::read_tool(), {{"path", path}, {"offset", offset}, {"limit", kAny}});
        if (page.is_error) {
            throw std::runtime_error(page.content);
        }
        const auto more = page.content.rfind(kMore);
        offset =
            more == std::string::npos ? 0 : std::stoll(page.content.substr(more + kMore.size()));
    }
    return pages;
}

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
