#pragma once

// fetch's `question` pass: a cheap-model call that keeps only what answers the question, so the raw
// page never enters the main context. The agent implements it with its `explore` role.

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <string>
#include <string_view>

namespace lol::tools {

class Summarizer {
public:
    Summarizer() = default;
    Summarizer(const Summarizer&) = delete;
    Summarizer& operator=(const Summarizer&) = delete;
    Summarizer(Summarizer&&) = delete;
    Summarizer& operator=(Summarizer&&) = delete;
    virtual ~Summarizer() = default;

    [[nodiscard]] virtual boost::asio::awaitable<std::expected<std::string, std::string>>
    answer(std::string_view question, std::string_view page) = 0;
};

} // namespace lol::tools
