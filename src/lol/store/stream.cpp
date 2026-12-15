#include "lol/store/stream.hpp"

#include <format>

namespace lol::store {

StreamingMessage::StreamingMessage(Db& db, std::int64_t id, Now now)
    : db_(&db), id_(id), now_(std::move(now)), last_write_(now_()) {
}

Result<StreamingMessage> StreamingMessage::begin(
    Db& db, std::int64_t session_id, std::string role, std::string model, Now now) {
    auto id = messages::append(db,
                               session_id,
                               NewMessage{.role = std::move(role),
                                          .content_json = "null",
                                          .model = std::move(model),
                                          .tokens = {},
                                          .snapshot_tree = std::nullopt,
                                          .complete = false},
                               now());
    if (!id) {
        return std::unexpected(id.error());
    }
    return StreamingMessage(db, *id, std::move(now));
}

Result<bool> StreamingMessage::tick(const std::function<std::string()>& render) {
    if (finished_) {
        return fail(Code::invalid, std::format("message {} is already finished", id_));
    }
    const TimePoint now = now_();
    if (now - last_write_ < kCheckpointEvery) {
        return false;
    }
    if (auto written = messages::update(*db_, id_, render(), false, Tokens{}, now); !written) {
        return std::unexpected(written.error());
    }
    last_write_ = now;
    return true;
}

Result<void> StreamingMessage::finish(std::string_view content_json, const Tokens& tokens) {
    if (finished_) {
        return fail(Code::invalid, std::format("message {} is already finished", id_));
    }
    auto written = messages::update(*db_, id_, content_json, true, tokens, now_());
    if (written) {
        finished_ = true;
    }
    return written;
}

} // namespace lol::store
