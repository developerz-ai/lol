#pragma once

#include "lol/config/scrub.hpp"
#include "lol/provider/message.hpp"
#include "lol/store/sessions.hpp"

#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace lol::app {

// A session's conversation as lol.db gives it back.
struct StoredHistory {
    std::vector<provider::Message> messages{};
    // Rows that no longer read as a message, and why the first one does not. Then `messages` is not
    // what the rows say: it takes their place at the next save.
    std::size_t lost = 0;
    std::string why{};
};

// One row that cannot be read (written by a newer lol, damaged by a disk) costs that message, never
// the session: a line that says so stands in its place, and a tool call or result it leaves without
// its other half is mended, because a provider refuses a request that holds one.
[[nodiscard]] StoredHistory read_back(std::span<const store::StoredMessage> rows);

// What lol.db keeps of a message: keys scrubbed, pictures left out (megabytes each; the result
// beside one names its file, so a resumed run can read it again).
[[nodiscard]] provider::Message stored_form(const provider::Message& message,
                                            const config::Scrubber& scrubber);

[[nodiscard]] store::Tokens tokens_of(const provider::Usage& u);

} // namespace lol::app
