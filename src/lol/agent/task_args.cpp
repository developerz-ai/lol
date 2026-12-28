#include "lol/agent/task_args.hpp"

#include "lol/agent/files.hpp"
#include "lol/agent/glob.hpp"
#include "lol/agent/ownership.hpp"

#include <boost/json/array.hpp>
#include <boost/json/value.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <iterator>
#include <span>
#include <system_error>
#include <utility>

namespace lol::agent {

namespace fs = std::filesystem;

boost::json::object task_schema() {
    auto str = boost::json::object{{"type", "string"}};
    return boost::json::object{
        {"type", "object"},
        {"properties",
         boost::json::object{
             {"id",
              boost::json::object{{"type", "string"},
                                  {"description", "an agent you started, or \"all\""}}},
             {"role",
              boost::json::object{
                  {"type", "string"},
                  {"description",
                   "worker (default) | explore | review | plan | advisor (sees the brief alone) | "
                   "a repo role"}}},
             {"prompt",
              boost::json::object{{"type", "string"},
                                  {"description", "the brief; only stop goes without"}}},
             {"why",
              boost::json::object{{"type", "string"}, {"description", "what the answer feeds"}}},
             {"files_owned",
              boost::json::object{{"type", "array"},
                                  {"items", str},
                                  {"description", "globs only this agent may edit"}}},
             {"model", str},
             {"thinking",
              boost::json::object{
                  {"type", "string"},
                  {"enum", boost::json::array{"off", "low", "medium", "high"}},
                  {"description",
                   "low: mechanical work; high: hard decisions; a cheap model one level more"}}},
             {"topic",
              boost::json::object{{"type", "string"},
                                  {"description", "a read-only agent's name: explore:<topic>"}}},
             {"worktree",
              boost::json::object{
                  {"type", "string"},
                  {"description", "its own branch lol/<name>, for a second PR in flight"}}},
             {"stop",
              boost::json::object{{"type", "boolean"},
                                  {"description", "with id: end it now, it keeps its context"}}},
             {"background",
              boost::json::object{{"type", "boolean"}, {"description", "return at once"}}},
         }},
        // Nothing is `required`: `stop` takes no prompt, and task() asks for one otherwise.
    };
}

std::string arg_string(const boost::json::object& args, std::string_view key) {
    if (const auto* v = args.if_contains(key); v != nullptr && v->is_string()) {
        return std::string(v->get_string());
    }
    return {};
}

std::expected<std::vector<std::string>, std::string>
files_owned_of(const boost::json::object& args) {
    std::vector<std::string> out;
    const auto* f = args.if_contains("files_owned");
    if (f == nullptr) {
        return out;
    }
    const auto is_string = [](const boost::json::value& g) { return g.is_string(); };
    if (!f->is_array() || !std::ranges::all_of(f->get_array(), is_string)) {
        return std::unexpected(std::string{"files_owned must be a list of globs"});
    }
    for (const auto& g : f->get_array()) {
        out.emplace_back(g.get_string());
    }
    return out;
}

std::expected<std::optional<provider::Reasoning>, std::string>
thinking_of(const boost::json::object& args) {
    const auto* v = args.if_contains("thinking");
    if (v == nullptr) {
        return std::nullopt;
    }
    using R = provider::Reasoning;
    static constexpr std::array<std::pair<std::string_view, R>, 4> kLevels{
        {{"off", R::off}, {"low", R::low}, {"medium", R::medium}, {"high", R::high}}};
    if (v->is_string()) {
        for (const auto& [name, level] : kLevels) {
            if (v->get_string() == name) {
                return level;
            }
        }
    }
    return std::unexpected(std::string{"thinking must be one of: off, low, medium, high"});
}

std::string glob_label(std::string_view glob) {
    glob = glob.substr(0, glob.find_first_of("*?[{"));
    while (glob.ends_with('/')) {
        glob.remove_suffix(1);
    }
    return std::string(glob);
}

std::string owned_label(const fs::path& cwd, const std::vector<std::string>& globs) {
    for (const auto& g : std::span(globs).first(std::min(globs.size(), kRosterGlobs))) {
        std::error_code ec;
        if (const auto dir = literal_prefix(g); !dir.empty() && fs::exists(cwd / dir, ec)) {
            return glob_label(g);
        }
    }
    return glob_label(globs.front());
}

std::vector<std::string> missing_paths(const fs::path& cwd, const std::vector<std::string>& globs) {
    const auto is_missing = [&cwd](const std::string& path) {
        const auto dir =
            has_wildcard(path) ? fs::path(literal_prefix(path)) : fs::path(path).parent_path();
        std::error_code ec;
        return !fs::exists(cwd / dir, ec) && !ec;
    };
    std::vector<std::string> out;
    std::ranges::copy_if(globs, std::back_inserter(out), [&](const std::string& g) {
        const auto alternatives = glob_alternatives(g);
        return alternatives && std::ranges::all_of(*alternatives, is_missing);
    });
    return out;
}

std::string topic_of(std::string_view prompt) {
    static constexpr auto kSkip = std::to_array<std::string_view>({
        "the",    "and",     "for",    "from",   "with",        "into",       "where",
        "what",   "which",   "how",    "why",    "who",         "all",        "every",
        "any",    "each",    "this",   "that",   "these",       "those",      "find",
        "look",   "check",   "read",   "list",   "search",      "see",        "audit",
        "review", "explore", "map",    "trace",  "investigate", "understand", "report",
        "tell",   "show",    "give",   "get",    "are",         "does",       "its",
        "our",    "you",     "your",   "please", "about",       "whether",    "then",
        "under",  "over",    "inside", "across", "code",        "repo",       "repository",
        "file",   "files",   "out",    "whole",  "current",     "existing",   "can",
        "should", "would",   "could",  "has",    "have",        "not",        "used",
    });
    auto words = prompt.substr(0, prompt.find('\n'));
    std::string word;
    while (!words.empty()) {
        auto t = trim_chars(next_piece(words, ' '), "`'\"()[]{},.:;!?\t");
        if (t.contains('/') && t.size() > 1) {
            auto label = glob_label(t);
            if (!label.empty()) {
                return label.substr(0, 40);
            }
        }
        std::string lower;
        for (const char c : t) {
            lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        const bool plain =
            lower.size() >= 3 && std::ranges::all_of(lower, [](char c) {
                return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_';
            });
        if (word.empty() && plain && std::ranges::find(kSkip, lower) == kSkip.end()) {
            word = lower.substr(0, 24);
        }
    }
    return word;
}

} // namespace lol::agent
