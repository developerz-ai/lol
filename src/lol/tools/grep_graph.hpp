#pragma once

// `grep {def}` and `grep {refs}` out of the code graph (code_index.hpp), in grep's own shape: by
// file, in path order, `line:text`, the lines read from disk.

#include "lol/tools/tool.hpp"
#include "lol/tools/walk.hpp"

#include <boost/asio/awaitable.hpp>

#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools {

// The files a lookup may answer from: those under the search root that the glob keeps, or the one
// file it names; never lol's own logs and config.
class LookupScope {
public:
    explicit LookupScope(const search::GrepQuery& q);
    [[nodiscard]] bool holds(const std::filesystem::path& abs) const;
    // Everything of the repository at `base`.
    [[nodiscard]] bool whole(const std::filesystem::path& base) const;

private:
    std::filesystem::path root_;
    std::filesystem::path scratch_;
    search::GlobFilter filter_;
    bool any_name_;
    bool one_file_;
};

struct GraphLookup {
    std::string name;
    bool max_given = false; // by the call: then the uncertain uses fill it too
    std::string more_call;  // the same call with twice the max
    // The lines in scope that hold a word, as a search for its uses finds them, and that search as
    // the next call. What the graph says is held against them: a line it does not account for is
    // counted, so an answer never reads as more than it is.
    std::function<boost::asio::awaitable<std::expected<search::GrepFindings, std::string>>(
        std::string_view)>
        words;
    std::function<std::string(std::string_view)> words_call;
};

// The uses of a symbol of the repository at `base`: the proven, then the uncertain, then what is
// not told apart. nullopt: ask lol's own index. That is so without a graph, for a name it does not
// know, and whenever it has no use to show: "none" is for a search to say.
[[nodiscard]] boost::asio::awaitable<std::optional<ToolResult>>
uses_in_graph(const search::GrepQuery& q,
              const GraphLookup& what,
              const std::filesystem::path& base,
              const Ctx& ctx);

// Where the graph has `name` defined, in scope: beside what lol's own index finds, as either knows
// files and languages the other does not. Empty when it does not answer.
[[nodiscard]] boost::asio::awaitable<std::vector<search::Site>>
definitions_in_graph(const search::GrepQuery& q,
                     const std::string& name,
                     const std::filesystem::path& base,
                     const Ctx& ctx);

} // namespace lol::tools
