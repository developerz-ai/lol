#include "lol/provider/error.hpp"

#include "lol/config/scrub.hpp"
#include "lol/net/https_client.hpp"
#include "lol/provider/catalog.hpp"
#include "lol/provider/json_util.hpp"

#include <boost/json/parse.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <span>
#include <utility>
#include <vector>

namespace lol::provider {

namespace {

// The index at `at` in a location (`3`, `[3]`, `.3`, `.[3]`), and `at` moved past it.
std::optional<std::size_t> location_index(std::string_view text, std::size_t& at) {
    constexpr std::size_t kMaxDigits = 6;
    if (at < text.size() && text[at] == '.') {
        ++at;
    }
    const bool bracket = at < text.size() && text[at] == '[';
    if (bracket) {
        ++at;
    }
    std::size_t n = 0;
    const auto from = at;
    while (at < text.size() && std::isdigit(static_cast<unsigned char>(text[at])) != 0 &&
           at - from < kMaxDigits) {
        n = (n * 10) + static_cast<std::size_t>(text[at] - '0');
        ++at;
    }
    if (at == from) {
        return std::nullopt;
    }
    if (bracket) {
        if (at >= text.size() || text[at] != ']') {
            return std::nullopt;
        }
        ++at;
    }
    return n;
}

bool is_image(const boost::json::object& o) {
    const auto type = json::string_at(o, "type");
    return type == "image" || type == "image_url" || type == "input_image";
}

// The pictures in `v`, in document order: Anthropic `image`, Chat `image_url`, Responses
// `input_image` blocks, in arrays and under `content` (a tool result's too), where every dialect
// keeps them. Nothing else is searched: a call's arguments may hold `{"type":"image"}` as data.
std::size_t count_images(const boost::json::value& v) {
    if (const auto* a = v.if_array()) {
        std::size_t n = 0;
        for (const auto& e : *a) {
            n += count_images(e);
        }
        return n;
    }
    const auto* o = v.if_object();
    if (o == nullptr) {
        return 0;
    }
    if (is_image(*o)) {
        return 1;
    }
    const auto* content = o->if_contains("content");
    return content != nullptr ? count_images(*content) : 0;
}

// One step of a location after its first key: an index (`.3`, `[3]`, `.[3]`) or a key.
struct Step {
    std::optional<std::size_t> index;
    std::string_view key;
};

std::vector<Step> location_steps(std::string_view text, std::size_t at) {
    std::vector<Step> steps;
    while (at < text.size()) {
        auto pos = at;
        if (const auto index = location_index(text, pos)) {
            steps.push_back({.index = index, .key = {}});
            at = pos;
            continue;
        }
        if (text[at] != '.') {
            break;
        }
        const auto from = at + 1;
        auto end = from;
        while (end < text.size() &&
               (std::isalpha(static_cast<unsigned char>(text[end])) != 0 || text[end] == '_')) {
            ++end;
        }
        if (end == from) {
            break;
        }
        steps.push_back({.index = std::nullopt, .key = text.substr(from, end - from)});
        at = end;
    }
    return steps;
}

// Walks `steps` down from `root` through arrays and `content` (where every dialect keeps its
// pictures), counting the pictures before each step's target. The ordinal only when the place is
// a picture or inside one (`.source.data`); any other place, or one that is not in what was
// sent, is no picture: never a guess.
std::optional<std::size_t> image_at(const boost::json::value& root, std::span<const Step> steps) {
    const boost::json::value* node = &root;
    std::size_t before = 0;
    for (const auto& step : steps) {
        if (const auto* o = node->if_object(); o != nullptr && is_image(*o)) {
            break;
        }
        const auto index = step.index;
        if (!index) {
            const auto* o = node->if_object();
            node = o != nullptr && step.key == "content" ? o->if_contains(step.key) : nullptr;
        } else if (const auto* a = node->if_array(); a != nullptr && *index < a->size()) {
            for (std::size_t i = 0; i < *index; ++i) {
                before += count_images((*a)[i]);
            }
            node = &(*a)[*index];
        } else {
            node = nullptr;
        }
        if (node == nullptr) {
            return std::nullopt;
        }
    }
    const auto* o = node->if_object();
    return o != nullptr && is_image(*o) ? std::optional{before} : std::nullopt;
}

} // namespace

std::optional<std::size_t> named_image(std::string_view error_body, std::string_view sent) {
    std::optional<boost::json::value> root;
    for (const std::string_view key : {std::string_view{"messages"}, std::string_view{"input"}}) {
        for (auto at = error_body.find(key); at != std::string_view::npos;
             at = error_body.find(key, at + 1)) {
            auto steps = location_steps(error_body, at + key.size());
            if (steps.empty() || !steps.front().index) {
                continue; // a word, not a place: `input_tokens`, "messages must alternate"
            }
            if (!root) {
                boost::system::error_code ec;
                root = boost::json::parse(sent, ec);
                if (ec) {
                    return std::nullopt;
                }
            }
            const auto* body = root->if_object();
            const auto* items = body != nullptr ? body->if_contains(key) : nullptr;
            if (items == nullptr) {
                continue;
            }
            if (auto ordinal = image_at(*items, steps)) {
                return ordinal;
            }
        }
    }
    return std::nullopt;
}

std::string_view to_string(ErrorKind kind) {
    static constexpr std::array<std::string_view, 11> kNames{"transport",
                                                             "cancelled",
                                                             "http",
                                                             "stream",
                                                             "truncated",
                                                             "config",
                                                             "store",
                                                             "broken",
                                                             "certificate",
                                                             "key",
                                                             "unset"};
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
    case net::Code::trust:
        return ErrorKind::trust;
    case net::Code::bad_url:
    case net::Code::protocol:
    case net::Code::too_many_redirects:
    case net::Code::redirect_refused:
    case net::Code::too_large:
        return ErrorKind::broken;
    }
    return ErrorKind::broken;
}

Error from_net(const net::Error& error, std::string_view provider) {
    const bool certificate = error.code == net::Code::tls || error.code == net::Code::trust;
    return Error{.kind = kind_of(error.code),
                 .message = error.message,
                 .provider = std::string{provider},
                 .fix = certificate ? error.fix : std::string{}};
}

namespace {

constexpr std::string_view kEnforcedCap = "enforced_spend_limit_reached";

// How a vendor says that a balance or a plan is spent when it does not answer 402, from its own
// docs and live replies. With the status it comes with: a 4xx may quote the request's words.
struct Spent {
    int status = 0;
    std::string_view said{};
};

constexpr std::array<Spent, 21> kSpent{{
    {.status = 400, .said = "credit balance is too low"},   // Anthropic
    {.status = 400, .said = "API usage limits"},            // Anthropic: the user's own spend cap
    {.status = 429, .said = kEnforcedCap},                  // Anthropic: the cap it sets
    {.status = 400, .said = "blocked_api_access"},          // Groq: a spending limit
    {.status = 403, .said = "Key limit exceeded"},          // OpenRouter: the key's own cap
    {.status = 403, .said = "openrouter_key_limit"},        // the same, by its name
    {.status = 403, .said = "openrouter_guardrail_budget"}, // a budget an admin set
    {.status = 403, .said = "openrouter_workspace_budget"},
    {.status = 429, .said = "exceeded_current_quota_error"}, // Kimi
    {.status = 429, .said = "billing_hard_limit_reached"},   // OpenAI, to the last 429 word
    {.status = 429, .said = "credit_balance_exhausted"},
    {.status = 429, .said = "_spend_limit_exceeded"}, // of the key, the project, the organization
    {.status = 429, .said = "organization_usage_limit_exceeded"},
    {.status = 429, .said = "billing_not_active"},
    {.status = 429, .said = "account_deactivated"},
    {.status = 429, .said = "\"1113\""}, // z.ai: insufficient balance or no resource package
    {.status = 429, .said = "\"1309\""}, // z.ai: the coding plan has expired
    {.status = 429, .said = "\"1311\""}, // z.ai: the plan does not include the model
    {.status = 429, .said = "\"1313\""}, // z.ai: limited until the user asks for access back
    {.status = 429, .said = "\"1314\""}, // z.ai: the enterprise package has expired
    {.status = 429, .said = "\"1315\""}, // z.ai: a key for another product
}};

// A plan's window (five hours, a week) that a clock fills again, told as a refusal without a time:
// Kimi's coding plans send a 403 or a 429, "You've reached your 5-hour usage limit. …".
bool window_spent(const Error& error) {
    return (error.status == 403 || error.status == 429) && error.body.contains("reached your") &&
           error.body.contains("usage limit") && !error.body.contains(kEnforcedCap);
}

// OpenRouter holds the price of every request under way against the balance: with several agents at
// work a 402 can mean only that theirs are not settled yet. It says so, and when to come back.
bool held_by_others(const Error& error) {
    return error.status == 402 && error.body.contains("in_flight_budget_exhausted");
}

// The codes and types that say "content refused", from the vendors' error pages (2026-12-25), each
// matched whole and only where a body names its error.
constexpr std::array<std::string_view, 11> kRefusals{
    "refusal",                  // OpenRouter's error_type; what Provider::stream makes of a stop
    "content_policy_violation", // OpenRouter, OpenAI
    "image_content_policy_violation",
    "content_filter", // Kimi, Azure
    "bio_policy",     // OpenAI: this and the next two
    "cyber_policy",
    "misalignment_policy_violation",
    "1301",                   // z.ai
    "data_inspection_failed", // Alibaba, in both of its spellings
    "DataInspectionFailed",
    "ResponsibleAIPolicyViolation", // Azure's inner error
};

// The same in words, where the code says no more than "bad request". Read in the message alone and
// under a 400 or 403 alone.
constexpr std::array<std::string_view, 6> kRefusalWords{
    "content filtering policy",         // Anthropic
    "flagged as potentially violating", // OpenAI: invalid_prompt, which is also a wrong input
    "limited access to this content for safety reasons",
    "Content Exists Risk",  // DeepSeek
    "Request blocked:",     // OpenRouter: a guardrail of the key's owner
    "considered high risk", // Kimi, through a gateway that drops the type
};

// Where a body holds its error, and what it holds of the upstream's: nothing else is searched, as a
// failed response repeats the request's tools and prompt.
bool names_refusal(const boost::json::object& o, bool by_words, int depth = 0) {
    constexpr int kDeepest = 5;
    if (depth == kDeepest) {
        return false;
    }
    for (const auto* key : {"code", "type", "error_type", "provider_code"}) {
        if (std::ranges::contains(kRefusals, json::string_at(o, key))) {
            return true;
        }
    }
    if (o.contains("flagged_input")) { // OpenRouter's moderation
        return true;
    }
    if (const auto code = json::int_at(o, "status_code"); code == 1026 || code == 1027) {
        return true; // MiniMax's base_resp: what went in, what came out
    }
    const auto said = json::string_at(o, "message");
    if (by_words && std::ranges::any_of(kRefusalWords, [&](auto w) { return said.contains(w); })) {
        return true;
    }
    for (const auto* key : {"error", "response", "metadata", "innererror", "base_resp"}) {
        if (const auto* inner = json::object_at(o, key);
            inner != nullptr && names_refusal(*inner, by_words, depth + 1)) {
            return true;
        }
    }
    if (const auto raw = json::string_at(o, "raw"); !raw.empty()) { // OpenRouter: the upstream's
        boost::system::error_code ec{};
        const auto inner = boost::json::parse(raw, ec);
        const auto* upstream = ec ? nullptr : inner.if_object();
        return upstream != nullptr && names_refusal(*upstream, by_words, depth + 1);
    }
    return false;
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
        if (gateway_refuses(error) || refuses_content(error)) {
            return false;
        }
        if (window_spent(error) || held_by_others(error)) {
            return true;
        }
        // A request larger than the limit itself: no wait makes it fit (OpenRouter, OpenAI). Of a
        // 5xx it is no reason to give up a run: an outage ends.
        if (error.status == 429 &&
            net::find_header(error.headers, "x-should-retry") == std::string_view{"false"}) {
            return false;
        }
        if (out_of_credit(error) || over_rate_size(error) || is_context_overflow(error) ||
            error.status == 501 || error.status == 505) {
            return false;
        }
        return error.status == 408 || error.status == 429 ||
               (error.status >= 500 && error.status < 600);
    case ErrorKind::cancelled:
    case ErrorKind::config:
    case ErrorKind::store:
    case ErrorKind::broken:
    case ErrorKind::trust:
    case ErrorKind::key:
    case ErrorKind::unset:
        return false;
    }
    return false;
}

} // namespace

// When the quota is back is usage_limit_reset's to say (fuel.hpp); the router asks it first.
bool out_of_credit(const Error& error) {
    if (window_spent(error) || held_by_others(error)) {
        return false;
    }
    return error.status == 402 || error.body.contains("insufficient_quota") ||
           std::ranges::any_of(kSpent, [&](const Spent& spent) {
               return error.status == spent.status && error.body.contains(spent.said);
           });
}

bool refuses_content(const Error& error) {
    if (error.kind != ErrorKind::http && error.kind != ErrorKind::stream) {
        return false;
    }
    boost::system::error_code ec{};
    const auto body = boost::json::parse(error.body, ec);
    const auto* o = ec ? nullptr : body.if_object();
    return o != nullptr && names_refusal(*o, error.status == 400 || error.status == 403);
}

bool over_rate_size(const Error& error) {
    return (error.status == 413 || error.status == 429) &&
           error.body.contains("Request too large") && error.body.contains("tokens per min");
}

bool over_size(const Error& error) {
    if (error.output_started ||
        (error.kind != ErrorKind::http && error.kind != ErrorKind::stream)) {
        return false;
    }
    return error.status == 413
               ? !is_context_overflow(error)
               : error.status == 400 && error.body.contains("payload size exceeds the limit");
}

bool is_retryable(const Error& error) {
    return !error.output_started && !error.only_this && passes_by_itself(error);
}

bool may_be_the_request(const Error& error) {
    return is_retryable(error) && error.status >= 500 && error.status != 503 &&
           error.status != 529 && !gateway_verdict(error) &&
           !net::find_header(error.headers, "retry-after") &&
           !net::find_header(error.headers, "retry-after-ms");
}

bool is_cut_off(const Error& error) {
    return error.output_started && passes_by_itself(error);
}

bool can_fail_over(const Error& error) {
    if (refuses_content(error)) {
        return true;
    }
    if (error.output_started) {
        return false;
    }
    if (is_retryable(error) || error.only_this || error.kind == ErrorKind::trust ||
        error.kind == ErrorKind::key || error.kind == ErrorKind::unset) {
        return true;
    }
    if ((error.kind != ErrorKind::http && error.kind != ErrorKind::stream) ||
        gateway_refuses(error)) {
        return false;
    }
    return error.status == 401 || error.status == 403 || error.status == 404 ||
           out_of_credit(error);
}

bool fails_for_good(const Error& error) {
    return can_fail_over(error) && !error.only_this && !is_retryable(error) &&
           !refuses_content(error);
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
    if (const auto* accounts = router->if_contains("accounts");
        accounts != nullptr && accounts->is_array()) {
        for (const auto& each : accounts->get_array()) {
            const auto* account = each.if_object();
            if (account == nullptr || json::string_at(*account, "reset_at").empty()) {
                continue;
            }
            // The first refusal of a pool names nobody, only the provider.
            const auto label = json::string_at(*account, "label");
            if (const auto name = label.empty() ? json::string_at(*account, "provider") : label;
                !name.empty()) {
                verdict.cooling.emplace_back(name);
            }
        }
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
    for (const auto* wrapper : {"error", "response", "base_resp"}) { // the last: MiniMax
        if (const auto* inner = o->if_contains(wrapper); inner != nullptr && inner->is_object()) {
            if (auto said = said_by(*inner, status); !said.message.empty()) {
                return said;
            }
        }
    }
    Said said{};
    for (const auto* key : {"message", "error", "detail", "status_msg"}) {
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

std::string body_line(const Error& error) {
    constexpr std::size_t kCut = 300;
    boost::system::error_code ec{};
    const auto v = boost::json::parse(error.body, ec);
    const auto said = ec ? Said{} : said_by(v, error.status);
    // Before the cut, as half a key is none that a scrubber knows. The provider's own is out of its
    // body already (redact()); of another provider's only the known shapes are found here.
    static const config::Scrubber kShapes{{}};
    auto line = kShapes.scrub(one_line(said.message.empty() ? error.body : said.message));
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

std::string describe(const Error& error) {
    std::string out = error.provider;
    if (!out.empty()) {
        out += error.model.empty() ? ": " : std::format("/{}: ", error.model);
    }
    const bool refused = refuses_content(error);
    if (refused) { // a status would send the user to a key that is in order
        out += "refused the content";
    } else if (error.status != 0) {
        out += std::format("{}", error.status);
    }
    // What kind of failure it was, only where neither a status nor the server says more.
    if (!refused && (!error.message.empty() || error.status == 0 || error.body.empty())) {
        out += error.status != 0 ? " " : "";
        out += error.message.empty() ? std::string{to_string(error.kind)} : error.message;
    }
    if (!error.body.empty()) {
        out += std::format(" — {}", body_line(error));
    }
    if ((refused || error.only_this) && out.ends_with('.')) { // more is said behind it
        out.pop_back();
    }
    if (error.only_this) {
        out += "; it answers other requests, so this one alone fails";
    }
    if (!error.fix.empty()) {
        out += std::format(" (fix: {})", error.fix);
    }
    for (auto other : error.no_help) {
        if (other.fix == error.fix) {
            other.fix.clear(); // said once
        }
        out += "; " + describe(other);
    }
    return out;
}

std::string in_brief(const Error& error) {
    return refuses_content(error)  ? "content refused"
           : error.status != 0     ? std::to_string(error.status)
           : error.message.empty() ? std::string{to_string(error.kind)}
                                   : error.message;
}

} // namespace lol::provider
