#include "lol/provider/estimate.hpp"

#include "lol/provider/json_writer.hpp"
#include "lol/provider/quirks.hpp"

#include <algorithm>
#include <cstdint>
#include <variant>

namespace lol::provider {

namespace {

// English runs at four bytes a token, code at three.
constexpr std::size_t kLikelyBytes = 4;
constexpr std::size_t kFewestBytes = 3;
// A picture, however many bytes it has: a screenshot is half of what the largest costs.
constexpr std::int64_t kLikelyPicture = 1000;
constexpr std::int64_t kLargestPicture = 2000;

struct Size {
    std::size_t bytes = 0;
    std::int64_t pictures = 0;
};

Size size_of(const Request& request) {
    Size size{.bytes = request.system.size() + request.system_tail.size()};
    for (const auto& tool : request.tools) {
        size.bytes += tool.name.size() + tool.description.size() + json::size_of(tool.schema);
    }
    for (const auto& message : request.messages) {
        size.bytes += text_bytes(message);
        size.pictures += std::ranges::count_if(
            message.parts, [](const Part& p) { return std::holds_alternative<Image>(p); });
    }
    return size;
}

std::int64_t tokens(std::size_t bytes, std::size_t per_token) {
    return static_cast<std::int64_t>(bytes / per_token) + 1;
}

} // namespace

std::size_t text_bytes(const Message& message) {
    std::size_t bytes = 0;
    for (const auto& part : message.parts) {
        if (const auto* text = std::get_if<Text>(&part)) {
            bytes += text->text.size();
        } else if (const auto* thinking = std::get_if<Thinking>(&part)) {
            bytes += thinking->text.size();
        } else if (const auto* call = std::get_if<ToolCall>(&part)) {
            bytes += call->name.size() + call->raw_args.size() + json::size_of(call->args);
        } else if (const auto* result = std::get_if<ToolResult>(&part)) {
            bytes += result->content.size();
        }
    }
    return bytes;
}

std::size_t body_bytes(const Request& request) {
    constexpr std::size_t kAround = 128; // a part's keys, quotes and ids; the request's own fields
    std::size_t bytes = (kAround * 4) + size_of(request).bytes;
    for (const auto& message : request.messages) {
        for (const auto& part : message.parts) {
            bytes += kAround;
            if (const auto* thinking = std::get_if<Thinking>(&part)) {
                bytes += thinking->signature.size();
            } else if (const auto* image = std::get_if<Image>(&part)) {
                bytes += image->base64.size();
            }
        }
    }
    return bytes + (bytes / 8); // what is escaped: line ends, quotes
}

Estimate estimate_usage(const Request& request, std::size_t received, const Usage& reported) {
    Estimate out{.likely = reported, .most = reported};
    if (reported.in + reported.cache_read + reported.cache_write == 0) {
        const auto size = size_of(request);
        out.likely.in = tokens(size.bytes, kLikelyBytes) + (size.pictures * kLikelyPicture);
        const auto most = tokens(size.bytes, kFewestBytes) + (size.pictures * kLargestPicture);
        // A prompt with cache marks may have been written to the cache whole, above its price.
        const auto& model = request.stands_for.empty() ? request.model : request.stands_for;
        (request.cache && cached_by_mark(model) ? out.most.cache_write : out.most.in) = most;
    }
    out.likely.out = std::max(reported.out, tokens(received, kLikelyBytes));
    out.most.out = std::max(reported.out, tokens(received, kFewestBytes));
    return out;
}

} // namespace lol::provider
