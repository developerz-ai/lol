#pragma once

// `grep {def}` and `grep {refs}` out of the code graph (code_index.hpp), in grep's own shape: by
// file, in path order, `line:text`, the lines read from disk.

#include "lol/tools/tool.hpp"
#include "lol/tools/walk.hpp"

#include <boost/asio/awaitable.hpp>

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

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
    bool refs = false;
    bool max_given = false; // by the call: then the uncertain uses fill it too
    std::string more_call;  // the same call with twice the max
};

// The answer for the repository at `base`; nullopt: ask lol's own index. That is so without a
// graph, for a name it does not know, and when what it knows of several definitions of the name
// says nothing about the files asked for.
[[nodiscard]] boost::asio::awaitable<std::optional<ToolResult>>
lookup_in_graph(const search::GrepQuery& q,
                const GraphLookup& what,
                const std::filesystem::path& base,
                const Ctx& ctx);

} // namespace lol::tools
