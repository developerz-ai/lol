#include "lol/app/pulser.hpp"

#include "lol/agent/history.hpp"
#include "lol/prompt/library.hpp"
#include "lol/prompt/render.hpp"
#include "lol/provider/error.hpp"
#include "lol/provider/events.hpp"

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/post.hpp>

#include <atomic>
#include <charconv>
#include <cstdlib>
#include <exception>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::app {

namespace asio = boost::asio;

namespace {

constexpr int kMaxTokens = 4096; // four lines, with room for a model that cannot but think
constexpr int kCutsInARow = 2;   // then this model does not fit a pulse in there

using Reply = std::expected<ui::Pulse, std::string>;

asio::awaitable<Reply> write_pulse(agent::Model& model,
                                   std::string session_secret,
                                   std::string model_ref,
                                   std::string prompt,
                                   std::optional<std::chrono::seconds> pace,
                                   std::atomic<int>& cut) {
    const std::vector<provider::Message> messages{agent::user_message(std::move(prompt))};
    provider::Request req;
    req.model = std::move(model_ref);
    req.messages = messages;
    req.max_tokens = kMaxTokens;
    req.reasoning = provider::Reasoning::off; // it retells a state: nothing to think about
    req.reasoning_chosen = true;
    req.agent = "pulse";
    req.session_secret = std::move(session_secret);
    req.cache = false; // nothing reads a cache written for one pulse
    provider::NullSink sink;
    const auto reply = co_await model.stream(req, sink);
    if (!reply) {
        co_return std::unexpected(provider::describe(reply.error()));
    }
    auto pulse = ui::parse_pulse(provider::text_of(*reply));
    if (reply->stop != provider::StopReason::max_tokens) {
        cut = 0;
    } else if (!pulse) {
        ++cut;
        co_return std::unexpected("the model spent all its tokens before it wrote one");
    }
    if (!pulse) {
        co_return std::unexpected(std::move(pulse.error().message));
    }
    co_return ui::clamp_eta(std::move(*pulse), pace);
}

std::expected<std::string, std::string> pulse_prompt(const ui::PulseSnapshot& state) {
    const auto tmpl = prompt::Library::builtin().get("prompts/pulse.md");
    if (!tmpl) {
        return std::unexpected("prompts/pulse.md is not embedded");
    }
    const auto values = ui::pulse_vars(state);
    const std::vector<prompt::Var> vars(values.begin(), values.end());
    auto text = prompt::render(*tmpl, vars);
    if (!text) {
        return std::unexpected(std::move(text.error().message));
    }
    return std::move(*text);
}

} // namespace

Pulser::Pulser(const asio::any_io_executor& executor,
               agent::Model& model,
               std::string session_secret,
               Done done)
    : strand_(asio::make_strand(executor))
    , model_(model)
    , session_secret_(std::move(session_secret))
    , done_(std::move(done)) {
}

Pulser::~Pulser() {
    cancel();
}

bool Pulser::start(std::string model_ref,
                   ui::PulseSnapshot state,
                   std::optional<std::chrono::seconds> pace) {
    auto prompt = pulse_prompt(state);
    auto finish = [this, state = std::move(state)](const std::exception_ptr& thrown,
                                                   Reply reply) mutable {
        if (thrown) {
            try {
                std::rethrow_exception(thrown);
            } catch (const std::exception& e) { // a cancelled call ends by throwing
                reply = std::unexpected(std::string{e.what()});
            }
        }
        bool dropped = false;
        {
            const std::scoped_lock lock(mutex_);
            dropped = dropped_;
        }
        if (!dropped) {
            done_(reply.transform([&](ui::Pulse& pulse) {
                if (state.finished.empty()) {
                    pulse.done.clear(); // no item ticked off: lol does not know what is done
                }
                return Written{.pulse = std::move(pulse), .state = std::move(state)};
            }));
        }
        // Notified under the lock: the waiter may destroy this the moment it is released.
        const std::scoped_lock lock(mutex_);
        running_ = false;
        ended_.notify_all();
    };
    {
        const std::scoped_lock lock(mutex_);
        if (running_) {
            return false;
        }
        running_ = true;
        dropped_ = false;
        if (prompt) { // posted under the lock: a cancel() comes after it on the strand
            asio::post(strand_,
                       [this,
                        model_ref = std::move(model_ref),
                        prompt = std::move(*prompt),
                        pace,
                        finish = std::move(finish)]() mutable {
                           asio::co_spawn(
                               strand_,
                               write_pulse(model_,
                                           session_secret_,
                                           std::move(model_ref),
                                           std::move(prompt),
                                           pace,
                                           cut_),
                               asio::bind_cancellation_slot(signal_->slot(), std::move(finish)));
                       });
            return true;
        }
    }
    finish(nullptr, std::unexpected(std::move(prompt.error())));
    return true;
}

bool Pulser::hopeless() const {
    return cut_ >= kCutsInARow;
}

void Pulser::cancel() {
    std::unique_lock lock(mutex_);
    if (!running_) {
        return;
    }
    dropped_ = true;
    // After the spawn start() posted: the strand runs them in order.
    asio::post(strand_, [signal = signal_] { signal->emit(asio::cancellation_type::terminal); });
    ended_.wait(lock, [this] { return !running_; });
}

namespace {

// A whole number above 0 from the environment.
std::optional<int> positive_env(const char* name) {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, before the run's threads
    const char* const set = std::getenv(name);
    if (set == nullptr) {
        return std::nullopt;
    }
    const std::string_view text{set};
    int value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    return ec == std::errc{} && value > 0 ? std::optional{value} : std::nullopt;
}

} // namespace

int test_clock_speed() {
    return positive_env("LOL_TEST_CLOCK_SPEED").value_or(1);
}

std::chrono::seconds pulse_interval() {
    constexpr int kEvery = 10 * 60;
    return std::chrono::seconds{positive_env("LOL_TEST_PULSE_S").value_or(kEvery)};
}

std::chrono::seconds probe_limit() {
    constexpr int kLimit = 10;
    static const std::chrono::seconds limit{positive_env("LOL_TEST_PROBE_S").value_or(kLimit)};
    return limit;
}

int status_interval_s() {
    constexpr int kEvery = 30;
    return positive_env("LOL_TEST_STATUS_S").value_or(kEvery);
}

} // namespace lol::app
