#pragma once

#include "lol/config/scrub.hpp"
#include "lol/provider/message.hpp"
#include "lol/store/sessions.hpp"
#include "lol/ui/pastes.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace lol::app {

// A session's conversation as lol.db gives it back.
struct StoredHistory {
    std::vector<provider::Message> messages{};
    // Rows that no longer read as a message, and why the first one does not.
    std::size_t lost = 0;
    std::string why{};
    // A row was lost or repaired: `messages` is not what the rows say, and takes their place at
    // the next save.
    bool changed = false;
};

// One row that cannot be read (written by a newer lol, damaged by a disk) costs that message, never
// the session: a line that says so stands in its place, and a tool call or result it leaves without
// its other half is mended, because a provider refuses a request that holds one. From the first
// changed row on nothing keeps its signed thinking.
[[nodiscard]] StoredHistory read_back(std::span<const store::StoredMessage> rows);

// What lol.db keeps of a message: keys scrubbed, pictures left out (megabytes each; the result
// beside one names its file, so a resumed run can read it again).
[[nodiscard]] provider::Message stored_form(const provider::Message& message,
                                            const config::Scrubber& scrubber);

// A line entered at the prompt as lol.db keeps it: `[{"typed":"why? "},{"pasted":"row 1\n…"}]`,
// keys scrubbed.
[[nodiscard]] std::string typed_to_json(std::span<const ui::Pastes::Piece> line,
                                        const config::Scrubber& scrubber);

// nullopt: not such a line (a newer lol's, a damaged one).
[[nodiscard]] std::optional<std::vector<ui::Pastes::Piece>> typed_from_json(std::string_view json);

// The repository whose typed lines a checkout shares: a worktree under `.claude/worktrees/`
// (`lol -w`) has those of the checkout it stands in, by git's word for it (its `.git` file), so a
// repository that was cloned in there keeps its own.
[[nodiscard]] std::filesystem::path typed_repo(const std::filesystem::path& checkout);

[[nodiscard]] store::Tokens tokens_of(const provider::Usage& u);

} // namespace lol::app
