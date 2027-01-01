#pragma once

// The strict checker every fake provider runs a model call through (findings QA10): a body the
// vendor refuses gets the vendor's own 400, so a green test means a real provider takes it too.
// It judges the bytes on the wire, after lol's encoder, in the three dialects:
//
// | Rule                    | Anthropic Messages                 | OpenAI Chat / Responses       |
// |-------------------------|------------------------------------|-------------------------------|
// | valid UTF-8, valid JSON | 400                                | 400                           |
// | thinking form per model | `enabled` on Claude ≥ 4.7, Fable,  | –                             |
// |                         | Mythos; `adaptive` on Claude ≤ 4.5;|                               |
// |                         | `disabled` on always-on models;    |                               |
// |                         | budget_tokens < 1024 or ≥ max_tok. |                               |
// | thinking bound to its   | a block signed by a strict fake    | –                             |
// | prefix                  | must follow the same system, tools |                               |
// |                         | and messages it was produced after |                               |
// |                         | (models with preserved thinking);  |                               |
// |                         | the latest turn's text unchanged   |                               |
// | every call answered     | tool_use ↔ tool_result next turn   | tool_calls ↔ tool messages;   |
// |                         |                                    | function_call ↔ _output       |
// | ids of calls            | Claude: letters, digits, `_`, `-`; | Chat: Claude's, the same      |
// |                         | no two in the conversation alike   |                               |
// | names of calls          | the same characters                | the same characters           |
// | arguments of calls      | an object                          | the JSON of an object         |
// | roles                   | user/assistant; no prefill on      | system/developer/user/        |
// |                         | Claude ≥ 4.6                       | assistant/tool                |
// | empty text              | text blocks non-empty, non-blank;  | an assistant message says     |
// |                         | content non-empty                  | something or calls            |
// | prompt_cache_key        | –                                  | ≤ 64 characters               |
// | ≤ 4 cache marks         | `cache_control` on a block         | the same (OpenRouter passes   |
// |                         |                                    | it to Anthropic)              |
//
// The messages are the vendors' documented ones (platform.claude.com/docs/en/api/errors and
// thinking-troubleshooting; OpenAI's as its API returns them). The UTF-8 one is the documented
// rule, never seen live (findings/gaps.md § Not covered), so only its status and type are pinned.
// OpenAI does not read a call's arguments. The servers that do are llama.cpp, whose words these are
// (its status is a 500), and vLLM until 2026, whose status it is.
//
// Signatures: a strict fake signs a thinking block it hands out with sign_thinking() — the hash
// of everything before the block, and of its text. A signature in any other form (a recorded
// fixture's) is not checked against a prefix; it was never produced here.

#include <boost/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace lol::test::strict {

enum class Wire : std::uint8_t { anthropic, openai_chat, openai_responses };

struct Refusal {
    int status = 400;
    std::string body; // the vendor's error JSON
};

namespace detail {

// Offset of the first byte that is not well-formed UTF-8 (RFC 3629: no overlongs, no
// surrogates, ≤ U+10FFFF), or npos.
inline std::size_t bad_utf8_at(std::string_view s) {
    std::size_t i = 0;
    const auto at = [&](std::size_t k) { return static_cast<unsigned char>(s[k]); };
    const auto cont = [&](std::size_t k) { return k < s.size() && (at(k) & 0xC0U) == 0x80U; };
    while (i < s.size()) {
        const unsigned c = at(i);
        if (c < 0x80U) {
            ++i;
            continue;
        }
        std::size_t len = 0;
        bool ok = false;
        if (c >= 0xC2U && c <= 0xDFU) {
            len = 2;
            ok = cont(i + 1);
        } else if (c >= 0xE0U && c <= 0xEFU) {
            len = 3;
            ok = cont(i + 1) && cont(i + 2) && !(c == 0xE0U && at(i + 1) < 0xA0U) &&
                 !(c == 0xEDU && at(i + 1) >= 0xA0U);
        } else if (c >= 0xF0U && c <= 0xF4U) {
            len = 4;
            ok = cont(i + 1) && cont(i + 2) && cont(i + 3) && !(c == 0xF0U && at(i + 1) < 0x90U) &&
                 !(c == 0xF4U && at(i + 1) >= 0x90U);
        }
        if (!ok) {
            return i;
        }
        i += len;
    }
    return std::string_view::npos;
}

inline std::string anthropic_error(std::string_view message) {
    return boost::json::serialize(
        boost::json::object{{"type", "error"},
                            {"error", {{"type", "invalid_request_error"}, {"message", message}}},
                            {"request_id", "req_strict_fake"}});
}

inline std::string openai_error(std::string_view message, std::string_view param) {
    boost::json::object error{{"message", message}, {"type", "invalid_request_error"}};
    error["param"] = param.empty() ? boost::json::value(nullptr) : boost::json::value(param);
    error["code"] = nullptr;
    return boost::json::serialize(boost::json::object{{"error", std::move(error)}});
}

inline Refusal refuse(Wire wire, std::string_view message, std::string_view param = {}) {
    return Refusal{.status = 400,
                   .body = wire == Wire::anthropic ? anthropic_error(message)
                                                   : openai_error(message, param)};
}

inline std::string_view str(const boost::json::value* v) {
    return v != nullptr && v->is_string() ? std::string_view{v->get_string()} : std::string_view{};
}

inline std::string_view str(const boost::json::object& o, std::string_view key) {
    return str(o.if_contains(key));
}

// `^[a-zA-Z0-9_-]+$`
inline bool plain(std::string_view name) {
    return !name.empty() &&
           name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                  "0123456789_-") == std::string_view::npos;
}

// A call in OpenAI's two formats, by the object with its `name` and `arguments`; `at`: where that
// object is in the body. A test's own body may leave either out.
inline std::optional<Refusal>
check_openai_call(Wire wire, const boost::json::object& call, const std::string& at) {
    if (call.contains("name") && !plain(str(call, "name"))) {
        return refuse(wire,
                      std::format("Invalid '{}.name': string does not match pattern. Expected a "
                                  "string that matches the pattern '^[a-zA-Z0-9_-]+$'.",
                                  at),
                      at + ".name");
    }
    if (call.contains("arguments")) {
        boost::system::error_code ec;
        const auto arguments = boost::json::parse(str(call, "arguments"), ec);
        if (ec || !arguments.is_object()) {
            return refuse(wire,
                          "Failed to parse tool call arguments as JSON: " +
                              (ec ? ec.message() : std::string{"no object"}),
                          at + ".arguments");
        }
    }
    return std::nullopt;
}

// FNV-1a 64: stable across processes and builds, unlike std::hash.
inline std::uint64_t fnv(std::string_view s, std::uint64_t h = 0xcbf29ce484222325ULL) {
    for (const char c : s) {
        h ^= static_cast<unsigned char>(c);
        h *= 0x100000001b3ULL;
    }
    return h;
}

// What the prefix check compares: keys sorted (the server reads values, not key order), cache
// marks dropped (they move between requests and never count); a bare string is the same as
// one text block (as_blocks).
inline boost::json::value canonical(const boost::json::value& v) {
    if (v.is_object()) {
        std::vector<std::string_view> keys;
        for (const auto& [k, x] : v.get_object()) {
            if (k != "cache_control") {
                keys.push_back(k);
            }
        }
        std::ranges::sort(keys);
        boost::json::object out;
        for (const auto k : keys) {
            out[k] = canonical(v.get_object().at(k));
        }
        return out;
    }
    if (v.is_array()) {
        boost::json::array out;
        for (const auto& x : v.get_array()) {
            out.push_back(canonical(x));
        }
        return out;
    }
    return v;
}

// Always an array: a bare string is its one text block, canonical like any other; anything else
// that is not a list holds no blocks (check_anthropic refuses it first).
inline boost::json::array as_blocks(const boost::json::value* v) {
    if (v != nullptr && v->is_string()) {
        return canonical(boost::json::array{{{"type", "text"}, {"text", v->get_string()}}})
            .get_array();
    }
    if (v != nullptr && v->is_array()) {
        return canonical(*v).get_array();
    }
    return {};
}

// The prefix hashes of one request's blocks: system, tools, the messages before a block and the
// blocks before it in its own message. Each message is made canonical and hashed once, as the
// running hash moves forward; ask for blocks in order (message, then block) or it starts over.
class Prefixes {
public:
    explicit Prefixes(const boost::json::object& body) : body_(body) { reset(); }

    std::uint64_t at(std::size_t message, std::size_t block) {
        if (message < done_) {
            reset();
        }
        const auto* all = body_.if_contains("messages");
        const auto* messages = all != nullptr && all->is_array() ? &all->get_array() : nullptr;
        for (; done_ < message && messages != nullptr && done_ < messages->size(); ++done_) {
            const auto& m = (*messages)[done_];
            if (m.is_object()) {
                hash_ = fnv(boost::json::serialize(boost::json::object{
                                {"role", str(m.get_object(), "role")},
                                {"content", as_blocks(m.get_object().if_contains("content"))}}),
                            hash_);
                hash_ = fnv(",", hash_);
            }
        }
        done_ = message;
        auto h = fnv(R"({"role":"assistant","content":[)", hash_);
        if (messages != nullptr && message < messages->size() && (*messages)[message].is_object()) {
            const auto content =
                as_blocks((*messages)[message].get_object().if_contains("content"));
            for (std::size_t j = 0; j < block && j < content.size(); ++j) {
                h = fnv(j == 0 ? "" : ",", h);
                h = fnv(boost::json::serialize(content[j]), h);
            }
        }
        return fnv("]}]}", h);
    }

private:
    void reset() {
        done_ = 0;
        hash_ = fnv(boost::json::serialize(
            boost::json::object{{"system", as_blocks(body_.if_contains("system"))},
                                {"tools", as_blocks(body_.if_contains("tools"))}}));
        hash_ = fnv(R"("messages":[)", hash_);
    }

    const boost::json::object& body_;
    std::uint64_t hash_ = 0;
    std::size_t done_ = 0;
};

constexpr std::string_view kSigned = "strict:";

// "claude-opus-4-7", "claude-sonnet-4-5-20250929", "anthropic/claude-opus-4.7",
// "claude-3-7-sonnet-latest" → family and version; nullopt for a model that is not Claude.
struct Claude {
    std::string family; // opus, sonnet, haiku, fable, mythos
    int major = 0;
    int minor = 0;

    [[nodiscard]] bool at_least(int ma, int mi) const {
        return major > ma || (major == ma && minor >= mi);
    }
};

inline std::optional<Claude> claude(std::string_view model) {
    const auto at = model.find("claude-");
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    Claude c;
    std::vector<int> numbers;
    auto rest = model.substr(at + 7);
    while (!rest.empty()) {
        const auto cut = rest.find_first_of("-.");
        const auto part = rest.substr(0, cut);
        rest = cut == std::string_view::npos ? std::string_view{} : rest.substr(cut + 1);
        if (!part.empty() && part.size() <= 2 &&
            part.find_first_not_of("0123456789") == std::string_view::npos) {
            numbers.push_back(std::stoi(std::string{part}));
        } else if (!part.empty() && part.find_first_of("0123456789") == std::string_view::npos &&
                   c.family.empty()) {
            c.family = part;
        }
        if (numbers.size() == 2) {
            break;
        }
    }
    const bool five_line = c.family == "fable" || c.family == "mythos"; // first released at 5
    if (numbers.empty() && !five_line) {
        return std::nullopt;
    }
    c.major = numbers.empty() ? 0 : numbers[0];
    c.minor = numbers.size() > 1 ? numbers[1] : 0;
    if (five_line) { // "claude-mythos-preview" has no version: still the 5.x line
        c.major = std::max(c.major, 5);
    }
    return c;
}

// Models whose thinking blocks carry a prefix binding (preserved thinking).
inline bool preserves_thinking(const Claude& c) {
    return c.family == "fable" || c.family == "mythos" || c.at_least(5, 5);
}

// Models where thinking is always on: `disabled` is refused.
inline bool always_thinks(const Claude& c) {
    return c.family == "fable" || c.family == "mythos" ||
           ((c.family == "opus" || c.family == "sonnet") && c.at_least(5, 5));
}

inline std::optional<Refusal> check_thinking_form(const boost::json::object& body) {
    const auto* thinking = body.if_contains("thinking");
    const auto model = claude(str(body, "model"));
    if (thinking == nullptr || !thinking->is_object() || !model) {
        return std::nullopt;
    }
    const auto type = str(thinking->get_object(), "type");
    const auto& c = *model;
    if (type == "enabled") {
        if (c.at_least(4, 7) || c.family == "fable" || c.family == "mythos") {
            return refuse(Wire::anthropic,
                          R"("thinking.type.enabled" is not supported for this model. Use )"
                          R"("thinking.type.adaptive" and "output_config.effort" to control )"
                          R"(thinking behavior.)");
        }
        const auto* budget = thinking->get_object().if_contains("budget_tokens");
        const auto* max = body.if_contains("max_tokens");
        if (budget == nullptr || !budget->is_int64() || budget->get_int64() < 1024) {
            return refuse(Wire::anthropic,
                          "thinking.enabled.budget_tokens: Input should be greater than or equal "
                          "to 1024");
        }
        if (max != nullptr && max->is_int64() && max->get_int64() <= budget->get_int64()) {
            return refuse(Wire::anthropic,
                          "`max_tokens` must be greater than `thinking.budget_tokens`. Please "
                          "consult our documentation at https://docs.claude.com/en/docs/"
                          "build-with-claude/extended-thinking#max-tokens-and-context-window-size");
        }
    } else if (type == "adaptive") {
        if (!c.at_least(4, 6)) {
            return refuse(Wire::anthropic, "adaptive thinking is not supported on this model");
        }
    } else if (type == "disabled") {
        if (always_thinks(c)) {
            return refuse(Wire::anthropic,
                          R"("thinking.type.disabled" is not supported for this model. Use )"
                          R"("thinking.type.adaptive" and to minimize thinking, set )"
                          R"("output_config.effort" to "low".)");
        }
    } else {
        return refuse(Wire::anthropic,
                      std::format(R"("thinking.type.{}" is not supported for this model.)", type));
    }
    return std::nullopt;
}

inline std::optional<Refusal> check_anthropic(const boost::json::object& body) {
    if (auto refusal = check_thinking_form(body)) {
        return refusal;
    }
    const auto* system = body.if_contains("system");
    if (system != nullptr && system->is_array()) {
        for (const auto& b : system->get_array()) {
            if (b.is_object() && str(b.get_object(), "text").empty()) {
                return refuse(Wire::anthropic, "system: text content blocks must be non-empty");
            }
        }
    }
    const auto* all = body.if_contains("messages");
    if (all == nullptr || !all->is_array()) {
        return refuse(Wire::anthropic, "messages: Field required");
    }
    const auto& messages = all->get_array();
    if (messages.empty()) {
        return refuse(Wire::anthropic, "messages: at least one message is required");
    }
    const auto model = claude(str(body, "model"));
    Prefixes prefixes{body};
    std::vector<std::string> open_calls;     // tool_use ids of the previous assistant turn
    std::set<std::string, std::less<>> used; // tool_use ids so far
    std::size_t open_turn = 0;
    std::size_t last_assistant = messages.size();
    for (std::size_t i = 0; i < messages.size(); ++i) {
        if (messages[i].is_object() && str(messages[i].get_object(), "role") == "assistant") {
            last_assistant = i;
        }
    }
    for (std::size_t i = 0; i < messages.size(); ++i) {
        if (!messages[i].is_object()) {
            return refuse(Wire::anthropic,
                          std::format("messages.{}: Input should be an object", i));
        }
        const auto& m = messages[i].get_object();
        const auto role = str(m, "role");
        if (role != "user" && role != "assistant") {
            return refuse(
                Wire::anthropic,
                std::format(R"(messages.{}.role: Input should be 'user' or 'assistant')", i));
        }
        const auto* raw = m.if_contains("content");
        if (raw == nullptr) {
            return refuse(Wire::anthropic, std::format("messages.{}.content: Field required", i));
        }
        if (!raw->is_string() && !raw->is_array()) {
            return refuse(Wire::anthropic,
                          std::format("messages.{}.content: Input should be a valid string or a "
                                      "valid list",
                                      i));
        }
        const auto content = as_blocks(raw);
        if (content.empty()) {
            return refuse(Wire::anthropic,
                          std::format("messages.{}: all messages must have non-empty content "
                                      "except for the optional final assistant message",
                                      i));
        }
        std::vector<std::string> calls;
        std::set<std::string, std::less<>> results;
        for (std::size_t j = 0; j < content.size(); ++j) {
            const auto& b = content[j];
            if (!b.is_object()) {
                continue;
            }
            const auto& block = b.get_object();
            const auto type = str(block, "type");
            if (type == "text") {
                const auto text = str(block, "text");
                if (text.empty()) {
                    return refuse(Wire::anthropic,
                                  "messages: text content blocks must be non-empty");
                }
                if (text.find_first_not_of(" \t\r\n") == std::string_view::npos) {
                    return refuse(Wire::anthropic,
                                  "messages: text content blocks must contain non-whitespace text");
                }
            } else if (type == "tool_use") {
                if (role != "assistant") {
                    return refuse(Wire::anthropic,
                                  std::format("messages.{}.content.{}: tool_use blocks may only "
                                              "appear in assistant messages",
                                              i,
                                              j));
                }
                const auto id = str(block, "id");
                if (model && !plain(id)) {
                    return refuse(Wire::anthropic,
                                  std::format("messages.{}.content.{}.tool_use.id: String should "
                                              "match pattern '^[a-zA-Z0-9_-]+$'",
                                              i,
                                              j));
                }
                if (!used.emplace(id).second && model) {
                    return refuse(
                        Wire::anthropic,
                        std::format("messages.{}.content.{}: `tool_use` ids must be unique", i, j));
                }
                if (block.contains("name") && !plain(str(block, "name"))) {
                    return refuse(Wire::anthropic,
                                  std::format("messages.{}.content.{}.tool_use.name: String should "
                                              "match pattern '^[a-zA-Z0-9_-]{{1,128}}$'",
                                              i,
                                              j));
                }
                if (const auto* input = block.if_contains("input");
                    input != nullptr && !input->is_object()) {
                    return refuse(Wire::anthropic,
                                  std::format("messages.{}.content.{}.tool_use.input: Input should "
                                              "be a valid dictionary",
                                              i,
                                              j));
                }
                calls.emplace_back(id);
            } else if (type == "tool_result") {
                const auto id = str(block, "tool_use_id");
                if (std::ranges::find(open_calls, id) == open_calls.end()) {
                    return refuse(
                        Wire::anthropic,
                        std::format("messages.{}.content.{}: unexpected `tool_use_id` found in "
                                    "`tool_result` blocks: {}. Each `tool_result` block must have "
                                    "a corresponding `tool_use` block in the previous message.",
                                    i,
                                    j,
                                    id));
                }
                results.emplace(id);
            } else if (type == "thinking" && role == "assistant") {
                const auto sig = str(block, "signature");
                if (sig.empty()) {
                    return refuse(Wire::anthropic,
                                  std::format("messages.{}.content.{}: Invalid `signature` in "
                                              "`thinking` block",
                                              i,
                                              j));
                }
                if (!sig.starts_with(kSigned) || !model) {
                    continue; // not produced by a strict fake: nothing to bind it to
                }
                const auto want_text = std::format("{:016x}", fnv(str(block, "thinking")));
                const auto got = sig.substr(kSigned.size());
                if (i == last_assistant && !got.ends_with(want_text)) {
                    return refuse(Wire::anthropic,
                                  std::format("messages.{}.content.{}: `thinking` or "
                                              "`redacted_thinking` blocks in the latest assistant "
                                              "message cannot be modified. These blocks must "
                                              "remain as they were in the original response.",
                                              i,
                                              j));
                }
                if (preserves_thinking(*model) &&
                    !got.starts_with(std::format("{:016x}", prefixes.at(i, j)))) {
                    return refuse(
                        Wire::anthropic,
                        std::format("messages.{}.content.{}: Invalid `signature` in `thinking` "
                                    "block. The block is bound to a different conversation. Remove "
                                    "the block, or set "
                                    "`thinking.block_binding.prefix_mismatch_behavior` to "
                                    "\"drop_block\". That setting requires the "
                                    "`thinking-binding-controls-2026-08-01` value in the "
                                    "`anthropic-beta` header.",
                                    i,
                                    j));
                }
            }
        }
        if (!open_calls.empty()) {
            std::string missing;
            for (const auto& id : open_calls) {
                if (!results.contains(id)) {
                    missing += (missing.empty() ? "" : ", ") + id;
                }
            }
            if (!missing.empty()) {
                return refuse(
                    Wire::anthropic,
                    std::format("messages.{}: `tool_use` ids were found without `tool_result` "
                                "blocks immediately after: {}. Each `tool_use` block must have a "
                                "corresponding `tool_result` block in the next message.",
                                open_turn,
                                missing));
            }
        }
        open_calls = std::move(calls);
        open_turn = i;
    }
    if (!open_calls.empty() || str(messages.back().get_object(), "role") == "assistant") {
        if (!open_calls.empty()) {
            return refuse(
                Wire::anthropic,
                std::format("messages.{}: `tool_use` ids were found without `tool_result` blocks "
                            "immediately after: {}. Each `tool_use` block must have a "
                            "corresponding `tool_result` block in the next message.",
                            open_turn,
                            open_calls.front()));
        }
        if (model && model->at_least(4, 6)) {
            return refuse(Wire::anthropic,
                          "This model does not support assistant message prefill. The "
                          "conversation must end with a user message.");
        }
    }
    return std::nullopt;
}

inline std::optional<Refusal> check_openai_chat(const boost::json::object& body) {
    const auto* all = body.if_contains("messages");
    if (all == nullptr || !all->is_array() || all->get_array().empty()) {
        return refuse(Wire::openai_chat,
                      "Invalid 'messages': empty array. Expected an array with minimum length 1, "
                      "but got an empty array instead.",
                      "messages");
    }
    const auto& messages = all->get_array();
    const auto model = claude(str(body, "model"));
    std::vector<std::string> open_calls;
    std::set<std::string, std::less<>> used; // ids of calls so far
    for (std::size_t i = 0; i < messages.size(); ++i) {
        const auto param = std::format("messages.[{}]", i);
        if (!messages[i].is_object()) {
            return refuse(
                Wire::openai_chat, "Invalid type for 'messages': expected an object.", param);
        }
        const auto& m = messages[i].get_object();
        const auto role = str(m, "role");
        if (role == "tool") {
            const auto id = str(m, "tool_call_id");
            const auto it = std::ranges::find(open_calls, id);
            if (it == open_calls.end()) {
                return refuse(Wire::openai_chat,
                              "Invalid parameter: messages with role 'tool' must be a response to "
                              "a preceeding message with 'tool_calls'.",
                              param + ".role");
            }
            open_calls.erase(it);
            continue;
        }
        if (!open_calls.empty()) {
            std::string missing;
            for (const auto& id : open_calls) {
                missing += (missing.empty() ? "" : ", ") + id;
            }
            return refuse(Wire::openai_chat,
                          std::format("An assistant message with 'tool_calls' must be followed by "
                                      "tool messages responding to each 'tool_call_id'. The "
                                      "following tool_call_ids did not have response messages: {}",
                                      missing),
                          "messages");
        }
        if (role != "system" && role != "developer" && role != "user" && role != "assistant") {
            return refuse(Wire::openai_chat,
                          std::format("Invalid value: '{}'. Supported values are: 'system', "
                                      "'assistant', 'user', 'function', 'tool', and 'developer'.",
                                      role),
                          param + ".role");
        }
        const auto* content = m.if_contains("content");
        const auto* calls = m.if_contains("tool_calls");
        const bool has_calls = calls != nullptr && calls->is_array() && !calls->get_array().empty();
        if (role == "assistant" && !has_calls &&
            (content == nullptr || content->is_null() ||
             (content->is_string() && content->get_string().empty()))) {
            return refuse(Wire::openai_chat,
                          "Invalid value for 'content': expected a string, got null.",
                          param + ".content");
        }
        if (role != "assistant" && (content == nullptr || content->is_null())) {
            return refuse(Wire::openai_chat,
                          "Invalid value for 'content': expected a string, got null.",
                          param + ".content");
        }
        if (has_calls) {
            for (std::size_t j = 0; j < calls->get_array().size(); ++j) {
                const auto& c = calls->get_array()[j];
                if (!c.is_object()) {
                    continue;
                }
                const auto id = str(c.get_object(), "id");
                if (model && (!plain(id) || !used.emplace(id).second)) { // OpenRouter passes it on
                    return refuse(
                        Wire::openai_chat,
                        std::format("Provider returned error: messages.{}.content.{}.tool_use.id: "
                                    "{}",
                                    i,
                                    j,
                                    plain(id) ? "`tool_use` ids must be unique"
                                              : "String should match pattern '^[a-zA-Z0-9_-]+$'"));
                }
                open_calls.emplace_back(id);
                const auto* function = c.get_object().if_contains("function");
                if (function != nullptr && function->is_object()) {
                    if (auto refusal = check_openai_call(
                            Wire::openai_chat,
                            function->get_object(),
                            std::format("messages[{}].tool_calls[{}].function", i, j))) {
                        return refusal;
                    }
                }
            }
        }
    }
    if (!open_calls.empty()) {
        return refuse(Wire::openai_chat,
                      std::format("An assistant message with 'tool_calls' must be followed by "
                                  "tool messages responding to each 'tool_call_id'. The following "
                                  "tool_call_ids did not have response messages: {}",
                                  open_calls.front()),
                      "messages");
    }
    return std::nullopt;
}

inline std::optional<Refusal> check_openai_responses(const boost::json::object& body) {
    const auto* all = body.if_contains("input");
    if (all == nullptr || !all->is_array()) {
        return std::nullopt; // a bare string input has nothing to pair
    }
    std::vector<std::string> calls;
    std::set<std::string, std::less<>> outputs;
    for (std::size_t i = 0; i < all->get_array().size(); ++i) {
        const auto& v = all->get_array()[i];
        if (!v.is_object()) {
            continue;
        }
        const auto& item = v.get_object();
        const auto type = str(item, "type");
        if (type == "function_call") {
            calls.emplace_back(str(item, "call_id"));
            if (auto refusal =
                    check_openai_call(Wire::openai_responses, item, std::format("input[{}]", i))) {
                return refusal;
            }
        } else if (type == "function_call_output") {
            const auto id = str(item, "call_id");
            if (std::ranges::find(calls, id) == calls.end()) {
                return refuse(Wire::openai_responses,
                              std::format("No tool call found for function call output with "
                                          "call_id {}.",
                                          id),
                              "input");
            }
            outputs.emplace(id);
        } else if (type.empty() || type == "message") {
            const auto role = str(item, "role");
            if (role != "system" && role != "developer" && role != "user" && role != "assistant") {
                return refuse(Wire::openai_responses,
                              std::format("Invalid value: '{}'. Supported values are: "
                                          "'assistant', 'system', 'developer', and 'user'.",
                                          role),
                              std::format("input[{}].role", i));
            }
        }
    }
    for (const auto& id : calls) {
        if (!outputs.contains(id)) {
            return refuse(Wire::openai_responses,
                          std::format("No tool output found for function call {}.", id),
                          "input");
        }
    }
    return std::nullopt;
}

// The cache marks of a list of blocks (system, tools, messages, input items): each item's own
// `cache_control`, and those of the blocks in its `content` (a message's, a tool result's).
// A tool's schema or a call's input is data: a key there named cache_control marks nothing.
inline std::size_t cache_marks(const boost::json::value* v) {
    std::size_t n = 0;
    if (v == nullptr || !v->is_array()) {
        return n;
    }
    for (const auto& x : v->get_array()) {
        if (x.is_object()) {
            n += x.get_object().contains("cache_control") ? 1U : 0U;
            n += cache_marks(x.get_object().if_contains("content"));
        }
    }
    return n;
}

inline std::size_t cache_marks(const boost::json::object& body) {
    std::size_t n = 0;
    for (const auto* list : {"system", "tools", "messages", "input"}) {
        n += cache_marks(body.if_contains(list));
    }
    return n;
}

} // namespace detail

// The vendor's refusal of this request body, or nullopt when the vendor takes it.
[[nodiscard]] inline std::optional<Refusal> check(Wire wire, std::string_view body) {
    if (const auto bad = detail::bad_utf8_at(body); bad != std::string_view::npos) {
        return wire == Wire::anthropic
                   ? detail::refuse(wire,
                                    std::format("The request body is not valid JSON: invalid "
                                                "UTF-8 at byte {}",
                                                bad))
                   : detail::refuse(wire,
                                    "We could not parse the JSON body of your request. (HINT: "
                                    "This likely means you aren't using your HTTP library "
                                    "correctly. The OpenAI API expects a JSON payload, but what "
                                    "was sent was not valid JSON.)");
    }
    boost::system::error_code ec;
    const auto parsed = boost::json::parse(body, ec);
    if (ec || !parsed.is_object()) {
        return detail::refuse(wire,
                              wire == Wire::anthropic
                                  ? "The request body is not valid JSON: " + ec.message()
                                  : std::string{"We could not parse the JSON body of your "
                                                "request."});
    }
    const auto& object = parsed.get_object();
    if (const auto marks = detail::cache_marks(object); marks > 4) {
        return detail::refuse(
            wire,
            std::format("A maximum of 4 blocks with cache_control may be provided. Found {}.",
                        marks));
    }
    // As OpenAI said it on 2026-12-23 (fixtures/sse/openrouter/400-cache-key.http).
    if (const auto key = detail::str(object, "prompt_cache_key").size();
        wire != Wire::anthropic && key > 64) {
        return detail::refuse(
            wire,
            std::format("Invalid 'prompt_cache_key': string too long. Expected a string with "
                        "maximum length 64, but got a string with length {} instead.",
                        key),
            "prompt_cache_key");
    }
    switch (wire) {
    case Wire::anthropic:
        return detail::check_anthropic(object);
    case Wire::openai_chat:
        return detail::check_openai_chat(object);
    case Wire::openai_responses:
        return detail::check_openai_responses(object);
    }
    return std::nullopt;
}

// The dialect a model call's URL speaks; nullopt for anything else (GET /models, a key check).
[[nodiscard]] inline std::optional<Wire> wire_of(std::string_view method, std::string_view target) {
    if (method != "POST") {
        return std::nullopt;
    }
    target = target.substr(0, target.find('?'));
    if (target.ends_with("/messages")) {
        return Wire::anthropic;
    }
    if (target.ends_with("/chat/completions")) {
        return Wire::openai_chat;
    }
    if (target.ends_with("/responses")) {
        return Wire::openai_responses;
    }
    return std::nullopt;
}

// The signature a strict fake gives a thinking block of the assistant turn it writes in answer
// to `request_body` (Anthropic): `before` holds the blocks the turn has ahead of it, as the
// next request will carry them back; `text` is its thinking. check() takes it back only behind
// the same system, tools, messages and blocks, and with the same text.
[[nodiscard]] inline std::string sign_thinking(std::string_view request_body,
                                               const boost::json::array& before,
                                               std::string_view text) {
    boost::system::error_code ec;
    auto parsed = boost::json::parse(request_body, ec);
    if (ec || !parsed.is_object()) {
        return "strict:unsigned"; // a body the checker refused: nothing to bind to
    }
    auto& body = parsed.get_object();
    auto& messages = body["messages"];
    if (!messages.is_array()) {
        messages = boost::json::array{};
    }
    // The new turn sits after every message sent, as the next request will hold it.
    messages.get_array().push_back({{"role", "assistant"}, {"content", before}});
    const auto at = messages.get_array().size() - 1;
    return std::format("{}{:016x}{:016x}",
                       detail::kSigned,
                       detail::Prefixes{body}.at(at, before.size()),
                       detail::fnv(text));
}

} // namespace lol::test::strict
