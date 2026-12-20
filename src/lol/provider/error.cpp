#include "lol/provider/error.hpp"

#include "lol/provider/json_util.hpp"

#include <boost/json/parse.hpp>

#include <array>
#include <cctype>
#include <format>
#include <utility>

namespace lol::provider {

std::string_view to_string(ErrorKind kind) {
    static constexpr std::array<std::string_view, 8> kNames{
        "transport", "cancelled", "http", "stream", "truncated", "config", "store", "broken"};
    return kNames.at(std::to_underlying(kind));
}

ErrorKind kind_of(net::Code code) {
    switch (code) {
    case net::Code::cancelled:
        return ErrorKind::cancelled;
    case net::Code::resolve:
    case net::Code::connect:
    case net::Code::tls:
    case net::Code::timeout:
    case net::Code::closed:
    case net::Code::proxy:
        return ErrorKind::transport;
    case net::Code::bad_url:
    case net::Code::protocol:
    case net::Code::too_many_redirects:
    case net::Code::redirect_refused:
    case net::Code::too_large:
        return ErrorKind::broken;
    }
    return ErrorKind::broken;
}

namespace {

// The wait it takes is not stated: an answer that says when the quota is back is
// usage_limit_reset's (fuel.hpp).
bool out_of_credit(const Error& error) {
    return error.status == 402 || error.body.contains("insufficient_quota");
}

bool gateway_refuses(const Error& error) {
    const auto verdict = gateway_verdict(error);
    return verdict && !verdict->retryable;
}

bool passes_by_itself(const Error& error) {
    switch (error.kind) {
    case ErrorKind::transport:
    case ErrorKind::truncated:
        return true;
    case ErrorKind::http:
    case ErrorKind::stream:
        if (out_of_credit(error) || error.status == 501 || error.status == 505 ||
            gateway_refuses(error)) {
            return false;
        }
        return error.status == 408 || error.status == 429 ||
               (error.status >= 500 && error.status < 600);
    case ErrorKind::cancelled:
    case ErrorKind::config:
    case ErrorKind::store:
    case ErrorKind::broken:
        return false;
    }
    return false;
}

} // namespace

bool is_retryable(const Error& error) {
    return !error.output_started && passes_by_itself(error);
}

bool is_cut_off(const Error& error) {
    return error.output_started && passes_by_itself(error);
}

bool can_fail_over(const Error& error) {
    if (error.output_started) {
        return false;
    }
    if (is_retryable(error)) {
        return true;
    }
    if ((error.kind != ErrorKind::http && error.kind != ErrorKind::stream) ||
        gateway_refuses(error)) {
        return false;
    }
    return error.status == 401 || error.status == 403 || error.status == 404 ||
           out_of_credit(error);
}

std::optional<GatewayVerdict> gateway_verdict(const Error& error) {
    if ((error.kind != ErrorKind::http && error.kind != ErrorKind::stream) ||
        !error.body.contains("\"router\"")) {
        return std::nullopt;
    }
    boost::system::error_code ec{};
    const auto body = boost::json::parse(error.body, ec);
    const auto* o = ec ? nullptr : body.if_object();
    const auto* inner = o != nullptr ? json::object_at(*o, "error") : nullptr;
    const auto* router = inner != nullptr ? json::object_at(*inner, "router") : nullptr;
    if (router == nullptr) {
        return std::nullopt;
    }
    GatewayVerdict verdict{};
    if (const auto* retryable = router->if_contains("retryable");
        retryable != nullptr && retryable->is_bool()) {
        verdict.retryable = retryable->get_bool();
    }
    if (const auto after = json::int_at(*router, "retry_after_s"); after && *after >= 0) {
        verdict.retry_after = std::chrono::seconds{*after};
    }
    return verdict;
}

bool refuses_thinking(const Error& error) {
    if (error.status != 400 || (error.kind != ErrorKind::http && error.kind != ErrorKind::stream)) {
        return false;
    }
    const auto said = [&](std::string_view words) {
        return error.body.contains(words) || error.message.contains(words);
    };
    return said("bound to a different conversation") ||
           (said("signature") && (said("invalid") || said("Invalid"))) ||
           (said("thinking") && said("cannot be modified"));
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

namespace {

struct Said {
    std::string message{};
    std::string code{};
};

// The message and code of the error shapes providers and gateways use: {"error": {"message",
// "code" | "type" | "status"}}, {"error": "text"}, {"message"}, {"detail"}, the same inside a
// one-element array or a Responses `response`. Nothing found: an empty message.
Said said_by(const boost::json::value& v, int status) {
    if (const auto* a = v.if_array(); a != nullptr && a->size() == 1 && a->front().is_object()) {
        return said_by(a->front(), status);
    }
    const auto* o = v.if_object();
    if (o == nullptr) {
        return {};
    }
    for (const auto* wrapper : {"error", "response"}) {
        if (const auto* inner = o->if_contains(wrapper); inner != nullptr && inner->is_object()) {
            if (auto said = said_by(*inner, status); !said.message.empty()) {
                return said;
            }
        }
    }
    Said said{};
    for (const auto* key : {"message", "error", "detail"}) {
        if (said.message = json::string_at(*o, key); !said.message.empty()) {
            break;
        }
    }
    for (const auto* key : {"code", "type", "status"}) {
        if (said.code = json::string_at(*o, key); !said.code.empty()) {
            break;
        }
    }
    if (const auto code = json::int_at(*o, "code"); said.code.empty() && code && *code != status) {
        said.code = std::format("{}", *code);
    }
    // OpenRouter: "Provider returned error", with the upstream's own words beside it. They are
    // JSON inside a string; unescaping there (\u002d, \/) could spell out a key that redact() did
    // not recognise, so the upstream's message is taken only as it stands in the raw text.
    if (const auto* meta = json::object_at(*o, "metadata")) {
        if (const auto raw = json::string_at(*meta, "raw"); !raw.empty()) {
            boost::system::error_code ec{};
            const auto inner = boost::json::parse(raw, ec);
            auto upstream = ec ? Said{} : said_by(inner, status);
            if (!raw.contains(upstream.message)) {
                upstream.message.clear();
            }
            said.message += said.message.empty() ? "" : ": ";
            said.message += upstream.message.empty() ? std::string{raw} : upstream.message;
        }
    }
    return said;
}

// One line that cannot move the cursor: control characters (C0, DEL, C1) become spaces, runs of
// spaces one.
std::string one_line(std::string_view text) {
    std::string out{};
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        const bool c1 = c == 0xC2 && i + 1 < text.size() &&
                        static_cast<unsigned char>(text[i + 1]) >= 0x80 &&
                        static_cast<unsigned char>(text[i + 1]) < 0xA0;
        if (c1) {
            ++i;
        }
        if (c1 || c <= 0x20 || c == 0x7F) {
            if (!out.empty() && out.back() != ' ') {
                out += ' ';
            }
        } else {
            out += text[i];
        }
    }
    if (out.ends_with(' ')) {
        out.pop_back();
    }
    return out;
}

std::string body_line(const Error& error) {
    constexpr std::size_t kCut = 300;
    boost::system::error_code ec{};
    const auto v = boost::json::parse(error.body, ec);
    const auto said = ec ? Said{} : said_by(v, error.status);
    auto line = one_line(said.message.empty() ? error.body : said.message);
    if (line.size() > kCut) {
        auto end = kCut; // back to a character boundary
        while (end > 0 && (static_cast<unsigned char>(line[end]) & 0xC0U) == 0x80U) {
            --end;
        }
        line.resize(end);
        line += "…";
    }
    if (const auto code = one_line(said.code);
        !said.message.empty() && !code.empty() && code.size() <= kCut && !line.contains(code)) {
        line += std::format(" ({})", code);
    }
    return line;
}

} // namespace

std::string describe(const Error& error) {
    std::string out = error.provider.empty() ? std::string{}
                                             : std::format("{}/{}: ", error.provider, error.model);
    if (error.status != 0) {
        out += std::format("{} ", error.status);
    }
    out += error.message.empty() ? std::string{to_string(error.kind)} : error.message;
    if (!error.body.empty()) {
        out += std::format(" — {}", body_line(error));
    }
    return out;
}

} // namespace lol::provider
