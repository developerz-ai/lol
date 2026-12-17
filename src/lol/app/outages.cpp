#include "lol/app/outages.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace lol::app {

std::chrono::milliseconds outage_gap(std::size_t n, double roll) {
    using std::chrono::seconds;
    static constexpr std::array<std::chrono::milliseconds, 6> kGaps{
        seconds{15}, seconds{30}, seconds{60}, seconds{120}, seconds{240}, seconds{300}};
    const auto gap = kGaps.at(std::min(n, kGaps.size() - 1));
    return std::chrono::duration_cast<std::chrono::milliseconds>(gap * (0.8 + (0.4 * roll)));
}

Outages::Wait::Wait(Outages& outages,
                    std::string provider,
                    std::chrono::system_clock::time_point since,
                    std::string_view why)
    : outages_(outages), provider_(std::move(provider)) {
    const std::scoped_lock lock(outages_.mutex_);
    auto& open = outages_.open_[provider_];
    if (open.waiting++ == 0) {
        open.id = ++outages_.last_id_;
        if (outages_.observer_ != nullptr) {
            outages_.observer_->on_wait(provider_, since, why);
        }
    }
    outage_ = open.id;
}

bool Outages::Wait::over() const {
    const std::scoped_lock lock(outages_.mutex_);
    const auto it = outages_.open_.find(provider_);
    return it == outages_.open_.end() || it->second.id != outage_;
}

Outages::Wait::~Wait() {
    const std::scoped_lock lock(outages_.mutex_);
    const auto it = outages_.open_.find(provider_);
    if (it == outages_.open_.end() || it->second.id != outage_) {
        return;
    }
    if (--it->second.waiting == 0) {
        outages_.open_.erase(it);
        if (outages_.observer_ != nullptr) {
            outages_.observer_->on_wait_over(provider_, false);
        }
    }
}

void Outages::answered(std::string_view provider) {
    const std::scoped_lock lock(mutex_);
    if (!answered_.contains(provider)) {
        answered_.emplace(provider);
    }
    if (const auto it = open_.find(provider); it != open_.end()) {
        open_.erase(it);
        if (observer_ != nullptr) {
            observer_->on_wait_over(provider, true);
        }
    }
}

bool Outages::has_answered(std::string_view provider) const {
    const std::scoped_lock lock(mutex_);
    return answered_.contains(provider);
}

bool Outages::any_answered() const {
    const std::scoped_lock lock(mutex_);
    return !answered_.empty();
}

} // namespace lol::app
