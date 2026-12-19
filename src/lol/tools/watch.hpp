#pragma once

// Sees edits of files lol loaded once (instructions, commands, roles, skills, MCP and lol's own
// config) by stat at fixed points: no thread, no inotify (docs/idea/08 § When a change takes
// effect).

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace lol::tools {

// One path a FileWatch looks at. `depth`: how many levels of a directory's entries its stamp
// covers; 0 = the path alone (is it there, and a file's stamp).
struct Watched {
    std::filesystem::path path;
    int depth = 0;

    friend bool operator==(const Watched&, const Watched&) = default;
};

// A file's stamp is what stat says of its content (FileStamp: device, inode, size, mtime, ctime);
// a directory's is its entries' names and stamps, `depth` levels down; links are followed. The
// baseline is taken at construction. One thread at a time.
class FileWatch {
public:
    FileWatch() = default;
    explicit FileWatch(std::vector<Watched> paths);

    // The watched paths that appeared, vanished or changed since the last call (or construction),
    // in the order given. Each change is reported once.
    [[nodiscard]] std::vector<std::filesystem::path> changed();

    [[nodiscard]] std::span<const Watched> paths() const { return paths_; }

private:
    std::vector<Watched> paths_;
    std::vector<std::string> stamps_;
};

} // namespace lol::tools
