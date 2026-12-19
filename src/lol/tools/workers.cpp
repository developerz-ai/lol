#include "lol/tools/workers.hpp"

#include <algorithm>
#include <thread>

namespace lol::tools {

std::size_t crew_helpers() noexcept {
    constexpr std::size_t kMaxWorkers = 8;
    const std::size_t cores = std::max(1U, std::thread::hardware_concurrency());
    return std::min(cores, kMaxWorkers) - 1;
}

Crew::Crew(const boost::asio::any_io_executor& pool,
           std::size_t helpers,
           std::function<void(std::size_t worker)> job)
    : door_(std::make_shared<Door>()) {
    door_->job = std::move(job);
    if (!pool) {
        return;
    }
    for (std::size_t i = 1; i <= helpers; ++i) {
        boost::asio::post(pool, [door = door_, i] {
            {
                const std::scoped_lock lock(door->m);
                if (door->closed) {
                    return; // started after the job ended: it is not ours any more
                }
                ++door->running;
            }
            door->job(i);
            const std::scoped_lock lock(door->m);
            --door->running;
            door->idle.notify_all();
        });
    }
}

void Crew::close() noexcept {
    std::unique_lock lock(door_->m);
    door_->closed = true;
    door_->idle.wait(lock, [this] { return door_->running == 0; });
}

} // namespace lol::tools
