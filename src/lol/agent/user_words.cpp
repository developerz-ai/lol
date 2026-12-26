#include "lol/agent/user_words.hpp"

#include "lol/agent/commands.hpp"
#include "lol/config/host_order.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <span>
#include <vector>

namespace lol::agent {

namespace {

// Of one line, a paste in it included; of all, the oldest go first.
constexpr std::size_t kMessageKept = std::size_t{32} * 1024;
constexpr std::size_t kWordsKept = std::size_t{256} * 1024;

bool letter(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool digit(char c) {
    return c >= '0' && c <= '9';
}

std::string lower(std::string_view s) {
    std::string out{s};
    std::ranges::transform(out, out.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    });
    return out;
}

// `text` up to what lol put behind the words: from `open` to `close`.
std::string_view before(std::string_view text, std::string_view open, std::string_view close) {
    const auto at = text.find(open);
    return at != text.npos && text.contains(close) ? text.substr(0, at) : text;
}

// Without the files attach_files() put behind it: up to the last end, as a file may hold that line.
std::string without_files(std::string text) {
    constexpr std::string_view kEnd = "\n</file>";
    const auto from = text.find("\n\n<file path=\"");
    const auto to = text.rfind(kEnd);
    if (from != text.npos && to != text.npos && to > from) {
        text.erase(from, to + kEnd.size() - from);
    }
    return text;
}

// `CLAUDE.md`, `CLAUDE.local.md` and `.claude/` with that word blanked.
std::string without_file_names(std::string_view text) {
    constexpr std::string_view kWord = "claude";
    std::string out{text};
    const auto low = lower(text);
    for (auto at = low.find(kWord); at != low.npos; at = low.find(kWord, at + kWord.size())) {
        const auto after = std::string_view{low}.substr(at + kWord.size());
        // Not `us.anthropic.claude-opus`: there a word stands before the dot.
        const bool hidden = at > 0 && low[at - 1] == '.' &&
                            (at == 1 || (!letter(low[at - 2]) && !digit(low[at - 2])));
        if (hidden || after.starts_with(".md") || after.starts_with(".local.md")) {
            out.replace(at, kWord.size(), kWord.size(), ' ');
        }
    }
    return out;
}

// A run of letters and digits, split into the word and the version in it: "qwen3" is qwen, 3;
// "k3", "4o" and "5" are versions alone; "70b", a size, is a word.
struct Part {
    std::string word;
    std::string version;
    std::size_t begin = 0; // in the text
    std::size_t end = 0;
    bool joined = false;  // one of " .-_" is all that parts it from the one before
    bool spaced = false;  // ... and it is the space
    bool follows = false; // in the sentence of the one before
};

std::vector<Part> parts_of(std::string_view text) {
    std::vector<Part> out;
    for (std::size_t at = 0; at < text.size();) {
        if (!letter(text[at]) && !digit(text[at])) {
            ++at;
            continue;
        }
        Part part{.word = {}, .version = {}, .begin = at};
        while (at < text.size() && (letter(text[at]) || digit(text[at]))) {
            ++at;
        }
        part.end = at;
        const auto whole = lower(text.substr(part.begin, at - part.begin));
        const auto letters = static_cast<std::size_t>(
            std::distance(whole.begin(), std::ranges::find_if(whole, digit)));
        if (letters == whole.size() || (letters < 2 && whole.back() == 'b')) {
            part.word = whole;
        } else if (letters < 2) {
            part.version = whole;
        } else {
            part.word = whole.substr(0, letters);
            part.version = whole.substr(letters);
        }
        if (!out.empty()) {
            const auto gap = text.substr(out.back().end, part.begin - out.back().end);
            part.spaced = gap == " ";
            part.joined = part.spaced || gap == "." || gap == "-" || gap == "_";
            part.follows = !gap.contains('\n') && !gap.contains(". ") && !gap.contains("! ") &&
                           !gap.contains("? ");
        }
        out.push_back(std::move(part));
    }
    return out;
}

// The version that begins at `parts[at]`: how many parts it has, and its numbers, "4.6" of "4.6v".
// A date behind it ("4.1-20250805", "v4-0731") is a version of its own.
struct Version {
    std::size_t parts = 0;
    std::string numbers;
};

Version version_at(std::span<const Part> parts, std::size_t at) {
    Version out;
    for (auto i = at; i < parts.size(); ++i) {
        const auto& p = parts[i];
        if (p.version.empty() ||
            (i > at && (!p.word.empty() || !p.joined || p.spaced || !digit(p.version.front()) ||
                        std::ranges::count_if(p.version, digit) > 2))) {
            break;
        }
        out.numbers += out.numbers.empty() ? "" : ".";
        std::ranges::copy_if(p.version, std::back_inserter(out.numbers), digit);
        ++out.parts;
    }
    return out;
}

// Words of a model's name that say its kind; in the user's text they are ordinary words.
bool names_a_kind(std::string_view word) {
    constexpr std::array kKinds{
        std::string_view{"air"},    std::string_view{"chat"},     std::string_view{"code"},
        std::string_view{"coder"},  std::string_view{"fast"},     std::string_view{"flash"},
        std::string_view{"floor"},  std::string_view{"free"},     std::string_view{"nitro"},
        std::string_view{"high"},   std::string_view{"instruct"}, std::string_view{"large"},
        std::string_view{"latest"}, std::string_view{"lite"},     std::string_view{"max"},
        std::string_view{"medium"}, std::string_view{"mini"},     std::string_view{"nano"},
        std::string_view{"plus"},   std::string_view{"preview"},  std::string_view{"pro"},
        std::string_view{"small"},  std::string_view{"thinking"}, std::string_view{"turbo"},
        std::string_view{"ultra"},  std::string_view{"vision"}};
    return word.size() < 2 || std::ranges::any_of(word, digit) || // "70b"
           std::ranges::contains(kKinds, word) || config::is_host_word(word);
}

// How the user's words name `vendor` ("z-ai", "moonshotai", "env.openrouter"), in letters alone:
// "zai" for "z.ai", "moonshotai" for "moonshot"; empty when they don't.
std::string vendor_said(std::span<const Part> said, std::string_view vendor) {
    constexpr std::size_t kTelling = 6; // letters of a word that is no ordinary one: never "open"
    const auto is_said = [&](const std::string& name) {
        for (std::size_t i = 0; i < said.size(); ++i) {
            std::string run;
            for (auto j = i; j < said.size() && (j == i || said[j].joined); ++j) {
                run += said[j].word;
                if (run == name || (run.size() >= kTelling && name.starts_with(run))) {
                    return true;
                }
                if (run.size() >= name.size()) {
                    break;
                }
            }
        }
        return false;
    };
    for (const auto part : {vendor, vendor.substr(vendor.rfind('.') + 1)}) { // npos + 1 == 0
        std::string name;
        std::ranges::copy_if(lower(part), std::back_inserter(name), letter);
        if (name.size() > 2 && is_said(name)) {
            return name;
        }
    }
    return {};
}

// "glm 4 workers" counts them; it names no version.
bool counts_agents(std::span<const Part> said, std::size_t after) {
    return after < said.size() && said[after].spaced &&
           (said[after].word.ends_with("agents") || said[after].word.ends_with("workers"));
}

// Where the versions said of the family at `said[at]` begin: "glm 5.1", "deepseek flash 1017",
// "opus version 5", "the old sonnet, 5".
std::vector<std::size_t> versions_of(std::span<const Part> said, std::size_t at) {
    std::vector<std::size_t> out;
    for (auto i = said[at].version.empty() ? at + 1 : at;
         i < said.size() && (i == at || said[i].follows);) {
        const auto& p = said[i];
        if (!p.version.empty() && (i == at || p.word.empty())) {
            const auto version = version_at(said, i);
            if (version.numbers.size() < 3 && counts_agents(said, i + version.parts)) {
                break;
            }
            out.push_back(i);
            i += version.parts;
        } else if (p.word == "version" || names_a_kind(p.word)) {
            ++i;
        } else {
            break;
        }
    }
    return out;
}

// One of `versions` is said of the family.
bool says(std::span<const Part> said,
          std::span<const std::string_view> family,
          std::span<const std::string> versions) {
    for (std::size_t i = 0; i < said.size(); ++i) {
        if (std::ranges::contains(family, said[i].word) &&
            std::ranges::any_of(versions_of(said, i), [&](std::size_t at) {
                return std::ranges::contains(versions, version_at(said, at).numbers);
            })) {
            return true;
        }
    }
    return false;
}

} // namespace

std::string typed_in(std::string_view message, const prompt::Library& library) {
    constexpr std::string_view kOpen = "<lol-reminder>";
    constexpr std::string_view kClose = "</lol-reminder>";
    constexpr std::string_view kTyped = "\u2709 from user: "; // render_mail()
    std::string out;
    std::string mail;
    for (;;) {
        const auto at = message.find(kOpen);
        out += message.substr(0, at);
        if (at == message.npos) {
            return without_prompts(without_files(std::move(out)), library) + mail;
        }
        message.remove_prefix(at + kOpen.size());
        const auto block = message.substr(0, message.find(kClose));
        if (block.starts_with(kTyped)) {
            mail += '\n' + without_files(std::string{block.substr(kTyped.size())});
        }
        message.remove_prefix(std::min(message.size(), block.size() + kClose.size()));
    }
}

void UserWords::heard(std::string_view text) {
    text = before(text, "\n\n<stdin>\n", "</stdin>"); // piped in beside the words (with_stdin)
    text_ += without_file_names(text.substr(0, kMessageKept));
    text_ += '\n';
    if (text_.size() > kWordsKept) {
        text_.erase(0, text_.size() - kWordsKept);
    }
}

bool UserWords::named(std::string_view ref) const {
    const auto said = parts_of(text_);
    const auto slash = ref.rfind('/');
    const auto model = parts_of(ref.substr(slash + 1)); // npos + 1 == 0
    if (std::ranges::any_of(model, [&](const Part& p) {
            return !names_a_kind(p.word) && std::ranges::contains(said, p.word, &Part::word);
        })) {
        return true;
    }
    if (slash == std::string_view::npos) {
        return false;
    }
    const auto vendor = ref.substr(0, slash);
    return !vendor_said(said, vendor.substr(vendor.rfind('/') + 1)).empty();
}

std::optional<UserWords::Reading> UserWords::without_guess(std::string_view name) const {
    // "zai/glm-4.6", "glm 4.6 from z.ai": the model's own name, and who serves it.
    std::vector<std::string_view> vendors;
    if (const auto from = lower(name).rfind(" from "); from != std::string::npos) {
        vendors.push_back(name.substr(from + 6));
        name = name.substr(0, from);
    }
    for (auto slash = name.find('/'); slash != std::string_view::npos; slash = name.find('/')) {
        vendors.push_back(name.substr(0, slash));
        name.remove_prefix(slash + 1);
    }
    const auto named = parts_of(name);
    std::vector<std::string> versions; // "4.1", "1017"
    for (std::size_t i = 0; i < named.size();) {
        const auto version = version_at(named, i);
        if (version.parts > 0) {
            versions.push_back(version.numbers);
        }
        i += std::max<std::size_t>(version.parts, 1);
    }
    if (versions.empty()) {
        return std::nullopt;
    }
    std::vector<std::string_view> family;
    for (const auto& p : named) {
        if (!names_a_kind(p.word)) {
            family.emplace_back(p.word);
        }
    }
    if (family.empty()) {
        return std::nullopt;
    }

    const auto said = parts_of(text_);
    if (says(said, family, versions) || says(parts_of(rules_), family, versions)) {
        return std::nullopt;
    }
    std::optional<std::size_t> last; // where the user named the family last
    for (std::size_t i = 0; i < said.size(); ++i) {
        last = std::ranges::contains(family, said[i].word) ? i : last;
        // "the 5.4 one", "k3": a version wherever it stands. A lone "5" is one only at its name.
        const auto& p = said[i];
        const bool alone = !p.version.empty() && p.word.empty();
        const auto numbers = alone ? version_at(said, i).numbers : std::string{};
        if ((numbers.contains('.') && std::ranges::contains(versions, numbers)) ||
            (alone && letter(p.version.front()) &&
             std::ranges::contains(named, p.version, &Part::version))) {
            return std::nullopt;
        }
    }
    Reading out;
    for (const auto vendor : vendors) {
        if (const auto theirs = vendor_said(said, vendor); !theirs.empty()) {
            out.from += (out.from.empty() ? "" : " ") + theirs;
        }
    }
    std::string version; // the user's own, at the last mention
    if (last) {
        for (const auto at : versions_of(said, *last)) {
            if (at != *last && !said[at].joined) {
                break; // "with glm, 3 bugs": no number to look a model up by
            }
            const auto end = said[at + version_at(said, at).parts - 1].end;
            const auto begin = said[at].begin + said[at].word.size();
            version += " " + text_.substr(begin, end - begin);
        }
        out.family = said[*last].word;
    } else if (!out.from.empty()) {
        out.family = family.front();
    } else {
        return std::nullopt;
    }
    for (const auto& p : named) {
        if (!p.word.empty()) {
            out.kind += (out.kind.empty() ? "" : " ") + p.word;
        }
    }
    out.family += version;
    out.kind += version;
    return out;
}

} // namespace lol::agent
