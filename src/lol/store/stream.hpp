#pragma once

#include "lol/store/clock.hpp"
#include "lol/store/db.hpp"
#include "lol/store/error.hpp"
#include "lol/store/sessions.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>

namespace lol::store {

// A message being streamed from the provider (docs/idea/16-systems-tricks.md § SQLite): deltas
// stay in memory and the row is rewritten at most every 2 s and at the end, so a crash (kill -9)
// loses at most 2 s of a partial message, never the session. The row exists from begin() with
// complete = 0, so a resume sees the partial and knows it is one.
class StreamingMessage {
public:
    static constexpr std::chrono::seconds kCheckpointEvery{2};

    [[nodiscard]] static Result<StreamingMessage>
    begin(Db& db, std::int64_t session_id, std::string role, std::string model, Now now);

    // Call after each delta. Renders and writes the row only when a checkpoint is due, so the
    // caller's JSON serialisation runs every 2 s, not per token. Returns whether it wrote.
    [[nodiscard]] Result<bool> tick(const std::function<std::string()>& render);

    // Writes the final content with complete = 1. The message is then done; further calls fail.
    [[nodiscard]] Result<void> finish(std::string_view content_json, const Tokens& tokens);

    [[nodiscard]] std::int64_t id() const { return id_; }

private:
    StreamingMessage(Db& db, std::int64_t id, Now now);
    Db* db_;
    std::int64_t id_;
    Now now_;
    TimePoint last_write_;
    bool finished_ = false;
};

} // namespace lol::store
