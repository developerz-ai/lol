#include "lol/provider/error.hpp"

#include <array>
#include <cctype>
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
    // A long secret is replaced wherever it appears. A short one only where it stands alone as a
    // token, so a seven-character key echoed back is hidden while "k" inside a word is not.
    constexpr std::size_t kLong = 8;
    const auto word = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-';
    };
    if (secret.empty() || text.find(secret) == std::string::npos) {
        return text;
    }
    // One pass into a new buffer: linear however often the secret repeats.
    std::string out{};
    out.reserve(text.size());
    std::size_t done = 0;
    for (auto at = text.find(secret); at != std::string::npos;) {
        const auto end = at + secret.size();
        const bool alone =
            (at == 0 || !word(text[at - 1])) && (end == text.size() || !word(text[end]));
        if (secret.size() >= kLong || alone) {
            out.append(text, done, at - done);
            out += kMark;
            done = end;
            at = text.find(secret, end);
        } else {
            at = text.find(secret, at + 1);
        }
    }
    out.append(text, done);
    return out;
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
