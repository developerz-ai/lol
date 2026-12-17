#include "lol/provider/seams.hpp"

#include <boost/asio/redirect_error.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>

namespace lol::provider {

namespace {

constexpr auto kStep = std::chrono::milliseconds{std::chrono::seconds{30}};

} // namespace

boost::asio::awaitable<bool>
sleep_until(Clock& clock, SystemTime until, std::chrono::milliseconds at_most) {
    while (at_most.count() > 0) {
        const auto rest = std::chrono::ceil<std::chrono::milliseconds>(until - clock.now());
        if (rest.count() <= 0) {
            break;
        }
        const auto step = std::min({rest, at_most, kStep});
        if (!co_await clock.sleep_for(step)) {
            co_return false;
        }
        at_most -= step;
    }
    co_return true;
}

boost::asio::awaitable<bool> SystemClock::sleep_for(std::chrono::milliseconds duration) {
    boost::asio::steady_timer timer(co_await boost::asio::this_coro::executor,
                                    std::chrono::nanoseconds{duration} / speed_);
    boost::system::error_code ec{};
    co_await timer.async_wait(boost::asio::redirect_error(boost::asio::use_awaitable, ec));
    co_return !ec; // operation_aborted: the turn was cancelled
}

} // namespace lol::provider
