#pragma once

#include <algorithm>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace lol::app {

// Whole lines of what a command writes in pieces. Of a line past kLineMax, which is data, its
// start.
class Lines {
public:
    static constexpr std::size_t kLineMax = std::size_t{1} << 20U;

    explicit Lines(std::function<void(std::string_view)> on_line) : on_line_(std::move(on_line)) {}

    void feed(std::string_view chunk) {
        for (auto eol = chunk.find('\n'); eol != chunk.npos; eol = chunk.find('\n')) {
            keep(chunk.substr(0, eol));
            on_line_(partial_);
            partial_.clear();
            chunk.remove_prefix(eol + 1);
        }
        keep(chunk);
    }

private:
    void keep(std::string_view text) {
        partial_ += text.substr(0, kLineMax - std::min(kLineMax, partial_.size()));
    }

    std::function<void(std::string_view)> on_line_;
    std::string partial_;
};

} // namespace lol::app
