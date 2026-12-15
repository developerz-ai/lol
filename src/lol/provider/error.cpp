#include "lol/provider/error.hpp"

#include <array>
#include <format>
#include <utility>

namespace lol::provider {

std::string_view to_string(ErrorKind kind) {
    static constexpr std::array<std::string_view, 7> kNames{
        "transport", "cancelled", "http", "stream", "truncated", "config", "store"};
    return kNames.at(std::to_underlying(kind));
}

bool is_retryable(const Error& error) {
    if (error.output_started) {
        return false;
    }
    switch (error.kind) {
    case ErrorKind::transport:
    case ErrorKind::truncated:
        return true;
    case ErrorKind::http:
    case ErrorKind::stream:
        switch (error.status) {
        case 429:
        case 500:
        case 502:
        case 503:
        case 504:
        case 529:
            return true;
        default:
            return false;
        }
    case ErrorKind::cancelled:
    case ErrorKind::config:
    case ErrorKind::store:
        return false;
    }
    return false;
}

bool can_fail_over(const Error& error) {
    if (error.output_started) {
        return false;
    }
    if (is_retryable(error)) {
        return true;
    }
    if (error.kind != ErrorKind::http && error.kind != ErrorKind::stream) {
        return false;
    }
    return error.status == 401 || error.status == 402 || error.status == 403 || error.status == 404;
}

std::string redact(std::string text, std::string_view secret) {
    constexpr std::string_view kMark = "[redacted]";
    // Real keys are long; replacing a few characters would garble text and protect nothing.
    constexpr std::size_t kMinSecret = 8;
    if (secret.size() < kMinSecret) {
        return text;
    }
    for (auto at = text.find(secret); at != std::string::npos;
         at = text.find(secret, at + kMark.size())) {
        text.replace(at, secret.size(), kMark);
    }
    return text;
}

std::string describe(const Error& error) {
    constexpr std::size_t kBodyCut = 300;
    std::string out = error.provider.empty() ? std::string{}
                                             : std::format("{}/{}: ", error.provider, error.model);
    if (error.status != 0) {
        out += std::format("{} ", error.status);
    }
    out += error.message.empty() ? std::string{to_string(error.kind)} : error.message;
    if (!error.body.empty()) {
        out += std::format(" — {}", std::string_view{error.body}.substr(0, kBodyCut));
    }
    return out;
}

} // namespace lol::provider
