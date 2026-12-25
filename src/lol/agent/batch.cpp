#include "lol/agent/batch.hpp"

#include "lol/agent/history.hpp"

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <cctype>
#include <format>
#include <optional>
#include <ranges>
#include <system_error>
#include <utility>

namespace lol::agent {

namespace {

// "\n\n[10 " + " · skipped]\n" around a call's name, at most (the middle dot is two bytes).
constexpr std::size_t kLabelOverhead = 24;

// A call's name in its label, cut: a name of any length must not pass the step's output budget.
constexpr std::size_t kLabelNameMax = 64;

std::string_view label_name(std::string_view name) {
    return utf8_prefix(name, kLabelNameMax);
}

constexpr std::string_view kShape =
    R"(batch takes {"calls": [{"tool": "read", "args": {...}}, ...]})";

// A JSON string that holds a JSON value is that value (weaker models stringify nested arguments).
boost::json::value unquoted(const boost::json::value& v) {
    if (!v.is_string()) {
        return v;
    }
    std::error_code ec;
    auto parsed = boost::json::parse(v.get_string(), ec);
    return ec ? v : parsed;
}

// The first of `keys` the object has with a value that is not null.
const boost::json::value* first_of(const boost::json::object& o,
                                   std::initializer_list<std::string_view> keys) {
    for (const auto key : keys) {
        if (const auto* v = o.if_contains(key); v != nullptr && !v->is_null()) {
            return v;
        }
    }
    return nullptr;
}

// `tool_uses`: as GPT models know it, from the tool they call multi_tool_use.parallel.
constexpr std::initializer_list<std::string_view> kCalls{"calls", "tool_uses"};

std::expected<boost::json::array, std::string> calls_of(const provider::ToolCall& batch) {
    boost::json::value calls;
    if (!batch.raw_args.empty()) { // arguments that did not parse as an object
        std::error_code ec;
        // A whole argument object sent as a JSON string inside the string is that object.
        auto parsed = unquoted(boost::json::parse(batch.raw_args, ec));
        if (ec || !parsed.is_object()) {
            return std::unexpected(std::format("batch: arguments are no JSON object; {}", kShape));
        }
        if (const auto* v = first_of(parsed.get_object(), kCalls)) {
            calls = unquoted(*v);
        }
    } else if (const auto* v = first_of(batch.args, kCalls)) {
        calls = unquoted(*v);
    }
    if (!calls.is_array() || calls.get_array().empty()) {
        return std::unexpected(std::format("batch: no calls; {}", kShape));
    }
    if (calls.get_array().size() > kBatchMaxCalls) {
        return std::unexpected(std::format("batch: {} calls, at most {} run in one batch; send the "
                                           "rest in another",
                                           calls.get_array().size(),
                                           kBatchMaxCalls));
    }
    return std::move(calls.get_array());
}

} // namespace

bool is_batch(std::string_view name) {
    return name == "multi_tool_use.parallel" ||
           std::ranges::equal(name, std::string_view{"batch"}, [](char a, char b) {
               return std::tolower(static_cast<unsigned char>(a)) == b;
           });
}

std::expected<std::vector<provider::ToolCall>, std::string>
open_batch(const provider::ToolCall& batch) {
    auto calls = calls_of(batch);
    if (!calls) {
        return std::unexpected(std::move(calls.error()));
    }
    std::vector<provider::ToolCall> out;
    out.reserve(calls->size());
    for (std::size_t i = 0; i < calls->size(); ++i) {
        const auto item = unquoted((*calls)[i]);
        const auto n = i + 1;
        const auto* tool = item.is_object()
                               ? first_of(item.get_object(), {"tool", "name", "recipient_name"})
                               : nullptr;
        if (tool == nullptr || !tool->is_string() || tool->get_string().empty()) {
            return std::unexpected(
                std::format("batch: call {} names no tool, so none ran; {}", n, kShape));
        }
        // GPT models are trained on `functions.read`.
        std::string_view name = tool->get_string();
        constexpr std::string_view kNamespace = "functions.";
        name.remove_prefix(name.starts_with(kNamespace) ? kNamespace.size() : 0);
        provider::ToolCall call{.id = std::format("{}#{}", batch.id, n),
                                .name = std::string(name),
                                .args = {},
                                .raw_args = {}};
        if (is_batch(call.name)) {
            return std::unexpected(std::format(
                "batch: call {} is a batch, so none ran; put its calls in this one", n));
        }
        // Models trained on other harnesses name the arguments differently.
        // Parsed here, not by the toolbox's repair: the loop's guards and records read call.args.
        const auto* given =
            first_of(item.get_object(), {"args", "arguments", "parameters", "input"});
        const auto args = given != nullptr ? unquoted(*given) : boost::json::value{};
        if (args.is_object()) {
            call.args = args.get_object();
        } else if (args.is_string()) {
            call.raw_args = std::string(args.get_string()); // no JSON: the toolbox refuses it
        } else if (!args.is_null()) {
            return std::unexpected(
                std::format("batch: call {} ({}) has args that are no object, so none ran; {}",
                            n,
                            call.name,
                            kShape));
        }
        out.push_back(std::move(call));
    }
    return out;
}

Opened open_reply(std::span<const provider::ToolCall> reply, bool offered) {
    Opened out;
    for (std::size_t k = 0; k < reply.size(); ++k) {
        out.first_of.push_back(out.calls.size());
        auto opened = offered && is_batch(reply[k].name) ? open_batch(reply[k])
                                                         : std::unexpected(std::string{});
        if (!opened) {
            out.calls.push_back(reply[k]);
            out.batch_of.push_back(kNoBatch);
            continue;
        }
        for (auto& c : *opened) {
            out.calls.push_back(std::move(c));
            out.batch_of.push_back(k);
        }
    }
    out.first_of.push_back(out.calls.size());
    return out;
}

std::size_t label_bytes(const Opened& opened) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < opened.calls.size(); ++i) {
        if (opened.batch_of[i] != kNoBatch) {
            n += label_name(opened.calls[i].name).size() + kLabelOverhead;
        }
    }
    return n;
}

CallOutcome skipped_in_batch(const provider::ToolCall& call, std::size_t failed) {
    return CallOutcome{
        .result =
            provider::ToolResult{.call_id = call.id,
                                 .content = std::format(
                                     "skipped: call {} of this batch failed, and this one may have "
                                     "counted on its change; send it again if it still applies",
                                     failed),
                                 .is_error = true},
        .malformed = false,
        .image = std::nullopt};
}

Closed close_batch(const provider::ToolCall& batch,
                   std::span<const provider::ToolCall> calls,
                   std::span<CallOutcome> outcomes,
                   std::span<const Ran> ran) {
    Closed closed;
    closed.result.call_id = batch.id;
    bool all_failed = !outcomes.empty();
    for (std::size_t i = 0; i < outcomes.size(); ++i) {
        auto& o = outcomes[i];
        const auto* mark = ran[i] == Ran::skipped ? " · skipped"
                           : o.result.is_error    ? " · error"
                                                  : "";
        all_failed = all_failed && o.result.is_error;
        closed.result.content += std::format("{}[{} {}{}]\n{}",
                                             i == 0 ? "" : "\n\n",
                                             i + 1,
                                             label_name(calls[i].name),
                                             mark,
                                             o.result.content);
        if (o.image) {
            closed.images.push_back(std::move(*o.image));
        }
        for (auto& more : o.more_images) {
            closed.images.push_back(std::move(more));
        }
    }
    // One call that worked is a result to read, not a failed call.
    closed.result.is_error = all_failed;
    return closed;
}

} // namespace lol::agent
