#include "lol/agent/history.hpp"

#include "lol/provider/json_util.hpp"

#include <boost/json/serialize.hpp>

#include <algorithm>
#include <cctype>

namespace lol::agent {

provider::Message user_message(std::string text) {
    provider::Message m;
    m.role = provider::Role::user;
    m.parts.emplace_back(provider::Text{std::move(text)});
    return m;
}

void add_user_text(provider::Messages& history, std::string text) {
    if (!history.empty() && history.back().role == provider::Role::user) {
        history.edit(history.size() - 1).parts.emplace_back(provider::Text{"\n\n" + text});
    } else {
        history.push_back(user_message(std::move(text)));
    }
}

std::vector<const provider::ToolCall*> tool_calls_of(const provider::Message& message) {
    std::vector<const provider::ToolCall*> out;
    for (const auto& part : message.parts) {
        if (const auto* c = std::get_if<provider::ToolCall>(&part)) {
            out.push_back(c);
        }
    }
    return out;
}

std::string string_arg(const boost::json::object& args, std::string_view key) {
    return std::string(provider::json::string_at(args, key));
}

std::string string_arg(const provider::ToolCall& call, std::string_view key) {
    return string_arg(call.args, key);
}

std::string join(std::span<const std::string> items, std::string_view sep) {
    std::string out;
    for (const auto& i : items) {
        if (!out.empty()) {
            out += sep;
        }
        out += i;
    }
    return out;
}

bool is_tool_result_turn(const provider::Message& message) {
    return !message.parts.empty() &&
           std::ranges::all_of(message.parts, [](const provider::Part& p) {
               return std::holds_alternative<provider::ToolResult>(p);
           });
}

std::size_t wire_bytes(const provider::Message& message) {
    std::size_t n = 0;
    for (const auto& part : message.parts) {
        if (const auto* t = std::get_if<provider::Text>(&part)) {
            n += t->text.size();
        } else if (const auto* th = std::get_if<provider::Thinking>(&part)) {
            n += th->text.size();
        } else if (const auto* c = std::get_if<provider::ToolCall>(&part)) {
            n += c->name.size() + boost::json::serialize(c->args).size();
        } else if (const auto* r = std::get_if<provider::ToolResult>(&part)) {
            n += r->content.size();
        } else if (const auto* img = std::get_if<provider::Image>(&part)) {
            // Billed by pixels, not bytes: at most kImageTokens, however big the file.
            n += std::min(img->base64.size() / 4, kImageTokens * 4);
        }
    }
    return n;
}

bool drop_images(provider::Message& message, std::string_view note) {
    const auto images = std::erase_if(message.parts, [](const provider::Part& p) {
        return std::holds_alternative<provider::Image>(p);
    });
    if (images == 0) {
        return false;
    }
    if (!append_to_last_result(message, note)) {
        message.parts.emplace_back(provider::Text{std::string(note)});
    }
    return true;
}

bool drop_images(provider::Messages& messages, std::size_t at, std::string_view note) {
    return std::ranges::any_of(
               messages[at].parts,
               [](const auto& p) { return std::holds_alternative<provider::Image>(p); }) &&
           drop_images(messages.edit(at), note);
}

bool drop_images(provider::Messages& messages, std::string_view note) {
    bool dropped = false;
    for (std::size_t i = 0; i < messages.size(); ++i) {
        dropped = drop_images(messages, i, note) || dropped;
    }
    return dropped;
}

std::size_t
drop_oldest_images(provider::Messages& messages, std::size_t bytes, std::string_view note) {
    struct Held {
        std::size_t at = 0; // the message
        std::size_t pictures = 0;
        std::size_t bytes = 0;
    };

    std::vector<Held> held;
    std::size_t all = 0;
    for (std::size_t i = 0; i < messages.size(); ++i) {
        Held here{.at = i};
        for (const auto& part : messages[i].parts) {
            if (const auto* image = std::get_if<provider::Image>(&part)) {
                ++here.pictures;
                here.bytes += image->base64.size();
            }
        }
        if (here.pictures > 0) {
            all += here.bytes;
            held.push_back(here);
        }
    }
    const auto enough = bytes > 0 ? bytes : all / 2;
    std::size_t gone = 0;
    std::size_t dropped = 0;
    for (const auto& here : held) {
        if (dropped > 0 && gone >= enough) {
            break;
        }
        (void)drop_images(messages, here.at, note);
        gone += here.bytes;
        dropped += here.pictures;
    }
    if (dropped > 0) {
        (void)strip_thinking_from(messages, held.front().at);
    }
    return dropped;
}

std::string_view first_line(std::string_view text, std::size_t max) {
    return utf8_prefix(text.substr(0, text.find('\n')), max);
}

std::string opening(std::string_view text, std::size_t max) {
    text = text.substr(0, text.find_last_not_of("\n ") + 1);
    text = text.substr(std::min(text.find_first_not_of("\n "), text.size()));
    const auto line = first_line(text, max);
    const auto* const more = line.size() == text.size()  ? ""
                             : text[line.size()] == '\n' ? " …"
                                                         : "…";
    return std::string{line} + more;
}

std::string folded(std::string_view text) {
    std::string out;
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if (std::isspace(u) == 0) {
            out += static_cast<char>(std::tolower(u));
        } else if (!out.empty() && out.back() != ' ') {
            out += ' ';
        }
    }
    return out;
}

std::set<std::string> words_of(std::string_view text) {
    std::set<std::string> out;
    std::string word;
    bool number = false;
    for (const char c : folded(text) + ' ') {
        const auto u = static_cast<unsigned char>(c);
        if (std::isalnum(u) != 0 || c == '_' || u >= 0x80) {
            word += c;
            number = number || std::isdigit(u) != 0;
            continue;
        }
        if (number || word.size() > 2) {
            out.insert(word);
        }
        word.clear();
        number = false;
    }
    return out;
}

std::size_t said_in(const std::set<std::string>& part, const std::set<std::string>& whole) {
    if (part.empty()) {
        return 100;
    }
    const auto shared = std::ranges::count_if(
        part, [&whole](const std::string& word) { return whole.contains(word); });
    return static_cast<std::size_t>(shared) * 100 / part.size();
}

bool append_to_last_result(provider::Message& message, std::string_view text) {
    for (auto it = message.parts.rbegin(); it != message.parts.rend(); ++it) {
        if (auto* r = std::get_if<provider::ToolResult>(&*it)) {
            r->content += '\n';
            r->content += text;
            return true;
        }
    }
    return false;
}

namespace {

// Drops the Thinking parts from message `from` on that `goes` says yes to.
std::size_t drop_thinking(provider::Messages& history,
                          std::size_t from,
                          bool (*goes)(const provider::Thinking&)) {
    const auto dropped = [goes](const provider::Part& p) {
        const auto* thinking = std::get_if<provider::Thinking>(&p);
        return thinking != nullptr && goes(*thinking);
    };
    std::size_t n = 0;
    for (auto i = from; i < history.size(); ++i) {
        if (std::ranges::any_of(history[i].parts, dropped)) {
            n += std::erase_if(history.edit(i).parts, dropped);
        }
    }
    return n;
}

} // namespace

std::size_t strip_thinking_from(provider::Messages& history, std::size_t from) {
    return drop_thinking(history, from, &provider::bound_to_prefix);
}

std::size_t strip_all_thinking(provider::Messages& history) {
    return drop_thinking(history, 0, [](const provider::Thinking&) { return true; });
}

} // namespace lol::agent
