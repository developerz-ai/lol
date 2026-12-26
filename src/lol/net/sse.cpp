#include "lol/net/sse.hpp"

#include "lol/simd/simd.hpp"

#include <format>

namespace lol::net {

namespace {

constexpr std::string_view kDefaultEvent = "message";
constexpr std::string_view kBom = "\xEF\xBB\xBF"; // UTF-8 byte order mark

Error too_large(std::size_t limit) {
    return make_error(Code::too_large, std::format("server-sent event exceeds {} bytes", limit));
}

} // namespace

SseParser::SseParser(std::pmr::memory_resource* memory, std::size_t max_event)
    : max_event_(max_event), line_(memory), data_(memory), event_(memory), id_(memory) {
}

void SseParser::feed(std::string_view chunk) {
    if (reset_pending_) {
        reset_event();
    }
    in_ = chunk;
    pos_ = 0;
}

bool SseParser::over_limit(std::size_t line) const noexcept {
    // The same sum whether a line arrives whole or split: the line so far, the event's data
    // so far, and the '\n' a further data line would add.
    return line + data().size() + (data_lines_ > 0 ? 1 : 0) > max_event_;
}

bool SseParser::skip_bom() {
    while (bom_seen_ < kBom.size() && pos_ < in_.size() && in_[pos_] == kBom[bom_seen_]) {
        ++pos_;
        ++bom_seen_;
    }
    if (bom_seen_ == kBom.size()) {
        bom_done_ = true;
    } else if (pos_ < in_.size()) {
        bom_done_ = true;
        line_.append(kBom.substr(0, bom_seen_)); // a false start: those bytes are text
    }
    return bom_done_;
}

std::expected<std::optional<SseEvent>, Error> SseParser::next() {
    if (reset_pending_) {
        reset_event();
    }
    if (!bom_done_ && !skip_bom()) {
        return std::nullopt; // the chunk ended inside a possible BOM
    }
    while (pos_ < in_.size()) {
        if (skip_lf_) {
            skip_lf_ = false;
            if (in_[pos_] == '\n') {
                ++pos_;
                continue;
            }
        }
        const auto rest = in_.substr(pos_);
        const auto found = simd::find_either(rest, '\n', '\r');
        const auto segment = rest.substr(0, found);
        if (found == simd::kNpos) {
            if (over_limit(line_.size() + segment.size())) {
                return std::unexpected(too_large(max_event_));
            }
            line_.append(segment);
            pos_ = in_.size();
            break;
        }
        pos_ += found + 1;
        if (rest[found] == '\r') {
            if (pos_ < in_.size()) {
                if (in_[pos_] == '\n') {
                    ++pos_;
                }
            } else {
                skip_lf_ = true;
            }
        }
        if (over_limit(line_.size() + segment.size())) {
            return std::unexpected(too_large(max_event_));
        }
        std::optional<SseEvent> event;
        if (line_.empty()) {
            event = process_line(segment, true);
        } else {
            line_.append(segment);
            event = process_line(line_, false);
            line_.clear();
        }
        if (event) {
            return event;
        }
    }
    // The chunk is used up: anything still pointing into it must be copied.
    materialize_data();
    return std::nullopt;
}

std::expected<std::optional<SseEvent>, Error> SseParser::finish() {
    if (reset_pending_) {
        reset_event();
    }
    in_ = {};
    pos_ = 0;
    skip_lf_ = false;
    if (!bom_done_) {
        bom_done_ = true;
        line_.append(kBom.substr(0, bom_seen_)); // the stream ended inside a BOM prefix
    }
    if (!line_.empty()) {
        // process_line copies or takes over what it keeps, so line_ may be cleared afterwards.
        auto event = process_line(line_, false);
        line_.clear();
        if (event) {
            return event;
        }
    }
    return dispatch();
}

std::optional<SseEvent> SseParser::process_line(std::string_view line, bool stable) {
    if (line.empty()) {
        return dispatch();
    }
    if (line.front() == ':') {
        return std::nullopt; // comment / keep-alive
    }
    std::string_view field = line;
    std::string_view value;
    if (const auto colon = line.find(':'); colon != std::string_view::npos) {
        field = line.substr(0, colon);
        value = line.substr(colon + 1);
        if (value.starts_with(' ')) {
            value.remove_prefix(1);
        }
    }
    if (field == "data") {
        if (data_lines_ == 0 && stable) {
            data_view_ = value;
        } else if (data_lines_ == 0) {
            // `line` is line_: a long one that came in many pieces changes hands, it is not copied.
            data_from_ = line.size() - value.size(); // the value ends its line
            data_.swap(line_);
            data_in_buffer_ = true;
        } else {
            materialize_data();
            data_.push_back('\n');
            data_.append(value);
        }
        ++data_lines_;
    } else if (field == "event") {
        event_.assign(value);
    } else if (field == "id") {
        if (value.find('\0') == std::string_view::npos) {
            id_.assign(value);
        }
    }
    // `retry` and unknown fields are ignored: reconnection is the caller's policy.
    return std::nullopt;
}

void SseParser::materialize_data() {
    if (data_lines_ > 0 && !data_in_buffer_) {
        data_.assign(data_view_);
        data_view_ = {};
        data_in_buffer_ = true;
    }
}

std::string_view SseParser::data() const noexcept {
    return data_in_buffer_ ? std::string_view(data_).substr(data_from_) : data_view_;
}

std::optional<SseEvent> SseParser::dispatch() {
    if (data_lines_ == 0) {
        event_.clear();
        return std::nullopt;
    }
    reset_pending_ = true;
    return SseEvent{
        .event = event_.empty() ? kDefaultEvent : std::string_view(event_),
        .data = data(),
        .id = id_,
    };
}

void SseParser::reset_event() {
    reset_pending_ = false;
    event_.clear();
    data_.clear();
    data_from_ = 0;
    data_view_ = {};
    data_lines_ = 0;
    data_in_buffer_ = false;
}

} // namespace lol::net
