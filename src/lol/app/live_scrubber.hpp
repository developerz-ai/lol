#pragma once

#include "lol/config/scrub.hpp"

#include <atomic>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace lol::app {

// The scrubber in use. One that a key renewed mid-run replaces stays alive: a stream of text may
// still go through it. Any thread.
class LiveScrubber {
public:
    void use(std::span<const std::string> secrets) {
        auto made = std::make_unique<const config::Scrubber>(secrets);
        const std::scoped_lock lock(mutex_);
        now_ = made.get();
        all_.push_back(std::move(made));
    }

    explicit operator bool() const { return now_.load() != nullptr; }

    const config::Scrubber& operator*() const { return *now_.load(); }

    const config::Scrubber* operator->() const { return now_.load(); }

private:
    std::mutex mutex_; // guards all_
    std::vector<std::unique_ptr<const config::Scrubber>> all_;
    std::atomic<const config::Scrubber*> now_{nullptr};
};

} // namespace lol::app
