#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace lol::prompt {
class Library;
} // namespace lol::prompt

namespace lol::agent {

// What the user typed in a message of a stored conversation: without the page of a command
// (without_prompts) and the files attached to it, and of what lol hung on it only the lines they
// typed meanwhile.
[[nodiscard]] std::string typed_in(std::string_view message, const prompt::Library& library);

// What the user said in a conversation, asked about the models main names. A model knows the
// versions of its training, not today's: told "use glm", it writes "zai/glm-4.6". A version the
// user never said is such a guess (docs/idea/04 § Dynamic). Not thread-safe.
class UserWords {
public:
    // One line of the user's, as typed: no page of a command, no file it attaches. What is piped in
    // beside it is not theirs; what it calls `CLAUDE.md` or `.claude/` is a file, and names no
    // model.
    void heard(std::string_view text);

    // The project's instructions, in place of the ones before. A version may be said in them; what
    // family the user means may not.
    void instructed(std::string text) { rules_ = std::move(text); }

    // How to look a model up instead of by its guessed version.
    struct Reading {
        std::string family; // as the user said it: "glm", "glm 5.1"
        std::string kind;   // the same with the rest of main's words: "claude haiku"
        std::string from;   // the vendor or provider, when the user named it: "zai"; else empty
    };

    // Nothing when `name` stands as it is: it has no version, the user said that version, or the
    // user named neither its family nor its vendor.
    [[nodiscard]] std::optional<Reading> without_guess(std::string_view name) const;

    // The user named the family of the model `ref`, or its vendor; the router it comes through is
    // neither.
    [[nodiscard]] bool named(std::string_view ref) const;

private:
    std::string text_; // newest last
    std::string rules_;
};

} // namespace lol::agent
