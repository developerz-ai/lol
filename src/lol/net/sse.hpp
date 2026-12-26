#pragma once

#include "lol/net/error.hpp"

#include <cstddef>
#include <expected>
#include <memory_resource>
#include <optional>
#include <string>
#include <string_view>

namespace lol::net {

// One dispatched server-sent event. Views stay valid until the next call to
// feed(), next() or finish() on the parser that produced them.
struct SseEvent {
    std::string_view event; // "message" when the stream sent no `event:` field
    std::string_view data;  // `data:` lines joined with '\n'
    std::string_view id;    // last event id seen on the stream (persists across events)
};

// Incremental text/event-stream parser (WHATWG HTML § 9.2.6) over the caller's
// receive buffer. Pull-style, so the reader can apply backpressure between events:
//
//   parser.feed(chunk);
//   for (;;) {
//       auto ev = parser.next();
//       if (!ev) { report(ev.error()); break; }  // Code::too_large
//       if (!*ev) break;                         // chunk used up: feed the next one
//       use(**ev);
//   }
//
// Zero-copy when an event's only `data:` line lies inside one chunk (the common
// case): `data` then points into that chunk. Otherwise the bytes are copied, once, into
// buffers that keep their capacity, so after warm-up the parser never allocates.
// Handles LF, CRLF and lone CR line ends, CR/LF split across chunks, comments,
// multi-line data, fields without a colon, partial lines across reads, and one leading
// UTF-8 BOM (even split across chunks).
class SseParser {
public:
    static constexpr std::size_t kDefaultMaxEvent = std::size_t{16} << 20U;

    explicit SseParser(std::pmr::memory_resource* memory = std::pmr::get_default_resource(),
                       std::size_t max_event = kDefaultMaxEvent);

    // Set the next chunk of bytes; it must stay alive until next() returns nullopt.
    void feed(std::string_view chunk);

    // The next complete event in the fed bytes, nullopt when the chunk is used up,
    // or Code::too_large when a line, or the event's data plus the line being read,
    // exceeds max_event (the same verdict however the bytes are split into chunks).
    [[nodiscard]] std::expected<std::optional<SseEvent>, Error> next();

    // End of stream. The spec discards an event without its trailing blank line;
    // providers often end on "data: [DONE]" with no final newline, so a pending
    // event with data is dispatched instead of dropped.
    [[nodiscard]] std::expected<std::optional<SseEvent>, Error> finish();

private:
    // `stable`: `line` is part of the fed chunk; else it is line_, whose buffer may be taken.
    std::optional<SseEvent> process_line(std::string_view line, bool stable);
    std::optional<SseEvent> dispatch();
    void reset_event();
    void materialize_data();
    [[nodiscard]] std::string_view data() const noexcept; // the event's, so far
    [[nodiscard]] bool over_limit(std::size_t line) const noexcept;
    bool skip_bom(); // true once the stream start is past any BOM

    std::string_view in_;
    std::size_t pos_ = 0;
    std::size_t max_event_;
    std::pmr::string line_;     // partial line carried across chunks
    std::pmr::string data_;     // joined data, from data_from_ on, when it can't be a view
    std::pmr::string event_;    // current `event:` value
    std::pmr::string id_;       // last event id
    std::size_t data_from_ = 0; // past the `data: ` of a line whose buffer was taken
    std::string_view data_view_;
    std::size_t data_lines_ = 0;
    bool data_in_buffer_ = false;
    bool skip_lf_ = false; // the previous chunk ended in CR; a leading LF belongs to it
    bool reset_pending_ = false;
    std::size_t bom_seen_ = 0; // BOM bytes matched at the start of the stream
    bool bom_done_ = false;
};

} // namespace lol::net
