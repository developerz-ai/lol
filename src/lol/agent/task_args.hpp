#pragma once

#include "lol/provider/reasoning.hpp"

#include <boost/json/object.hpp>

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What main writes in a `task` call: its schema, its arguments read, and what they say an agent is
// about, for its name. No agent and no lock in here: the hive (subagents.hpp) acts on it.
namespace lol::agent {

[[nodiscard]] boost::json::object task_schema();

// A string argument; empty when it is missing or no string.
[[nodiscard]] std::string arg_string(const boost::json::object& args, std::string_view key);

[[nodiscard]] std::expected<std::vector<std::string>, std::string>
files_owned_of(const boost::json::object& args);

// `task {thinking}`: unset, or one of the four levels; anything else names them.
[[nodiscard]] std::expected<std::optional<provider::Reasoning>, std::string>
thinking_of(const boost::json::object& args);

// The literal directories of a glob: `src/net/**` → `src/net`.
[[nodiscard]] std::string glob_label(std::string_view glob);

// What a worker holds, for its name: the first of `globs` (one at least) that is there, since a
// guess at a directory says nothing; else the first. A few looks at the disk at most.
[[nodiscard]] std::string owned_label(const std::filesystem::path& cwd,
                                      const std::vector<std::string>& globs);

// What a read-only agent's brief is about, for its name (`explore:auth`): the first path it
// names, else its first word that names a thing rather than an action.
[[nodiscard]] std::string topic_of(std::string_view prompt);

// Those of `globs` that look in a directory that does not exist, each of their alternatives: a new
// one, or a wrong guess. One look at the disk for each, less than claiming it takes.
[[nodiscard]] std::vector<std::string> missing_paths(const std::filesystem::path& cwd,
                                                     const std::vector<std::string>& globs);

} // namespace lol::agent
