#pragma once

#include "lol/config/scrub.hpp"
#include "lol/provider/messages.hpp"
#include "lol/store/sessions.hpp"
#include "lol/tools/fs.hpp"

#include <cstddef>
#include <expected>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace lol::app {

// What the summaries of a session replaced, word for word, as text that a model greps
// (docs/idea/03 § Compaction). A file for main, rendered from lol.db; one for each subagent, whose
// messages lol.db does not have, from what its compactions hand over. Keys are masked, pictures and
// thinking left out. The files stand in the session's scratchpad, which owns them: they go with it.
// Any thread; it blocks on the disk.
class Transcript {
public:
    // How a summary names main's file: by the scratchpad, never by its path. That is a new one in
    // every open, a stored summary would name the last one's, and a summary written again is a
    // conversation the vendor has not cached. Where the scratchpad is, main always knows from its
    // environment, a resume's news included (app/sent.hpp).
    static constexpr std::string_view kMain = "history.txt in your scratchpad";

    // A file keeps the newest of its messages, up to this much; a subagent's conversation is one
    // slice of the work, main's all of it.
    static constexpr std::size_t kMainBytes = static_cast<std::size_t>(store::kArchiveBytes);
    static constexpr std::size_t kAgentBytes = std::size_t{1} << 20U;
    // Of so many subagents; past it the file written longest ago goes. A run of days has hundreds,
    // and where /tmp is a tmpfs the files are memory.
    static constexpr std::size_t kAgentFiles = 16;

    explicit Transcript(std::filesystem::path scratchpad) : scratchpad_(std::move(scratchpad)) {}

    // Main's file, anew: `rows` = the session's archive, then, where a compaction is about to
    // replace them, its messages. A message that the archive holds again because a compaction kept
    // it is written once. On an error the file is as it was before.
    [[nodiscard]] std::expected<void, std::string> write(std::vector<store::StoredMessage> rows,
                                                         const config::Scrubber& scrubber);

    // Puts `replaced` behind what the file of `agent` has. Returns how its summary names the file;
    // empty when there is none and nothing for it.
    [[nodiscard]] std::expected<std::string, std::string> add(std::string_view agent,
                                                              const provider::Messages& replaced,
                                                              const config::Scrubber& scrubber);

private:
    struct Agent {
        std::string name;
        std::string file;
        std::size_t messages = 0;   // so many were written to it: the next one's number
        tools::FileStamp written{}; // the file itself, as an agent may put another in its place
    };

    std::mutex mutex_; // one write at a time; guards what follows
    std::filesystem::path scratchpad_;
    std::vector<Agent> agents_; // the one written last at the end
    std::size_t files_ = 0;     // made so far: two names never share a file
};

} // namespace lol::app
