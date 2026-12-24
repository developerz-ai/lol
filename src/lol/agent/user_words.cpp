#include "lol/agent/user_words.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <span>
#include <vector>

namespace lol::agent {

namespace {

// The user's own words come first in a message, before the files it attaches; the oldest go first.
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

// A run of letters and digits, split into the word and the version in it: "qwen3" is qwen, 3;
// "k3", "4o" and "5" are versions alone; "70b", a size, is a word.
struct Part {
    std::string word;
    std::string version;
    std::size_t begin = 0; // in the text
    std::size_t end = 0;
    bool joined = false; // one of " .-_" is all that parts it from the one before
    bool spaced = false; // ... and it is the space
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
        if (!out.empty() && part.begin == out.back().end + 1) {
            const char gap = text[part.begin - 1];
            part.spaced = gap == ' ';
            part.joined = part.spaced || gap == '.' || gap == '-' || gap == '_';
        }
        out.push_back(std::move(part));
    }
    return out;
}

// The version that begins at `parts[at]`: how many parts it has, and its numbers, "4.6" of "4.6v".
struct Version {
    std::size_t parts = 0;
    std::string numbers;
};

Version version_at(std::span<const Part> parts, std::size_t at) {
    Version out;
    for (auto i = at; i < parts.size(); ++i) {
        const auto& p = parts[i];
        if (p.version.empty() ||
            (i > at && (!p.word.empty() || !p.joined || p.spaced || !digit(p.version.front())))) {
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
        std::string_view{"air"},   std::string_view{"chat"},   std::string_view{"code"},
        std::string_view{"coder"}, std::string_view{"fast"},   std::string_view{"flash"},
        std::string_view{"free"},  std::string_view{"high"},   std::string_view{"instruct"},
        std::string_view{"large"}, std::string_view{"latest"}, std::string_view{"lite"},
        std::string_view{"max"},   std::string_view{"medium"}, std::string_view{"mini"},
        std::string_view{"nano"},  std::string_view{"plus"},   std::string_view{"preview"},
        std::string_view{"pro"},   std::string_view{"small"},  std::string_view{"thinking"},
        std::string_view{"turbo"}, std::string_view{"ultra"},  std::string_view{"vision"}};
    return word.size() < 2 || std::ranges::any_of(word, digit) || // "70b"
           std::ranges::contains(kKinds, word);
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

} // namespace

void UserWords::heard(std::string_view text) {
    text_ += text.substr(0, kMessageKept);
    text_ += '\n';
    if (text_.size() > kWordsKept) {
        text_.erase(0, text_.size() - kWordsKept);
    }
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
    const auto first =
        std::ranges::find_if(named, [](const Part& p) { return !p.version.empty(); });
    if (first == named.end()) {
        return std::nullopt;
    }
    const auto guess =
        version_at(named, static_cast<std::size_t>(std::distance(named.begin(), first)));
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
    std::optional<std::size_t> last; // where the user named the family last
    for (std::size_t i = 0; i < said.size(); ++i) {
        const bool here = std::ranges::contains(family, said[i].word);
        last = here ? i : last;
        if (said[i].version.empty() || version_at(said, i).numbers != guess.numbers) {
            continue;
        }
        // "5.4" and "k3" are versions wherever they stand; a lone "5" is one only at its name.
        const bool at_its_name = here || (said[i].word.empty() && said[i].joined &&
                                          std::ranges::contains(family, said[i - 1].word));
        if (at_its_name || guess.numbers.contains('.') ||
            (said[i].word.empty() && letter(said[i].version.front()) &&
             said[i].version == first->version)) {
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
        const auto& at = said[*last];
        const bool glued = !at.version.empty();
        const auto next = *last + (glued ? 0 : 1);
        if (glued || (next < said.size() && said[next].joined && said[next].word.empty())) {
            const auto theirs = version_at(said, next);
            if (theirs.numbers.contains('.') || !counts_agents(said, next + theirs.parts)) {
                const auto begin = glued ? at.begin + at.word.size() : said[next].begin;
                version = text_.substr(begin, said[next + theirs.parts - 1].end - begin);
            }
        }
        out.family = at.word;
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
    if (!version.empty()) {
        out.family += " " + version;
        out.kind += " " + version;
    }
    return out;
}

} // namespace lol::agent
