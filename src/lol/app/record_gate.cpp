#include "lol/app/record_gate.hpp"

#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <array>
#include <utility>

namespace lol::app {

namespace asio = boost::asio;

bool only_looks(std::string_view tool) {
    // Not `skill`: a skill's text may hold commands that lol runs.
    static constexpr std::array<std::string_view, 6> kLooks{
        "done_when", "glob", "grep", "read", "todo", "web"};
    return std::ranges::binary_search(kLooks, tool);
}

RecordGate::RecordGate(agent::Toolbox& base,
                       const asio::any_io_executor& executor,
                       std::function<asio::awaitable<void>()> record)
    : base_(base), record_(std::move(record)), token_(executor, 1) {
    token_.try_send(boost::system::error_code{});
}

asio::awaitable<void> RecordGate::ensure() {
    if (recorded_) {
        co_return;
    }
    co_await token_.async_receive(asio::use_awaitable);

    struct Back {
        Token& token;

        explicit Back(Token& t) : token(t) {}

        Back(const Back&) = delete;
        Back& operator=(const Back&) = delete;
        Back(Back&&) = delete;
        Back& operator=(Back&&) = delete;

        ~Back() { token.try_send(boost::system::error_code{}); }
    };

    const Back back{token_};
    if (!recorded_) {
        co_await record_();
        recorded_ = true;
    }
}

asio::awaitable<agent::CallOutcome> RecordGate::call(const provider::ToolCall& call,
                                                     const agent::CallContext& ctx) {
    if (!only_looks(call.name)) {
        co_await ensure();
    }
    co_return co_await base_.call(call, ctx);
}

} // namespace lol::app
