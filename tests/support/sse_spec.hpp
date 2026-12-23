#pragma once

// The oracle for lol::net::SseParser: the event stream format read as its specification says.

#include <ostream>
#include <string>
#include <vector>

namespace lol::test {

struct SseSpecEvent {
    std::string event;
    std::string data;
    std::string id;

    friend bool operator==(const SseSpecEvent&, const SseSpecEvent&) = default;

    friend std::ostream& operator<<(std::ostream& out, const SseSpecEvent& e) {
        return out << e.event << "|" << e.data << "|" << e.id;
    }
};

// WHATWG HTML § 9.2.6 word for word, over the whole text at once: nothing shared with SseParser.
// One difference is lol's own (SseParser::finish): the end of the stream ends the last line and
// the last event.
inline std::vector<SseSpecEvent> by_the_book(std::string text) {
    if (text.starts_with("\xEF\xBB\xBF")) {
        text.erase(0, 3);
    }
    std::string lines;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r') {
            lines.push_back('\n');
            i += i + 1 < text.size() && text[i + 1] == '\n' ? 1U : 0U;
        } else {
            lines.push_back(text[i]);
        }
    }
    lines += "\n\n";
    std::vector<SseSpecEvent> out;
    std::string data;
    std::string type;
    std::string id;
    for (std::size_t at = 0; at < lines.size();) {
        const auto end = lines.find('\n', at);
        const std::string line = lines.substr(at, end - at);
        at = end + 1;
        if (line.empty()) {
            if (!data.empty()) {
                data.pop_back(); // the last line's '\n'
                out.push_back({.event = type.empty() ? "message" : type, .data = data, .id = id});
            }
            data.clear();
            type.clear();
            continue;
        }
        const auto colon = line.find(':');
        if (colon == 0) {
            continue;
        }
        const std::string field = line.substr(0, colon);
        std::string value = colon == std::string::npos ? "" : line.substr(colon + 1);
        if (value.starts_with(' ')) {
            value.erase(0, 1);
        }
        if (field == "event") {
            type = value;
        } else if (field == "data") {
            data += value + "\n";
        } else if (field == "id" && !value.contains('\0')) {
            id = value;
        }
    }
    return out;
}

} // namespace lol::test
