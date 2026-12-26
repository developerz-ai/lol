#include "lol/app/tree_print.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/user_work.hpp"

#include <algorithm>
#include <format>
#include <string_view>
#include <system_error>
#include <vector>

namespace lol::app {

namespace fs = std::filesystem;

namespace {

// The root, what the index marks (files git was told not to look at, submodules), and the tree.
// The copy keeps the index's time: by it git tells a file written in the same moment from one it
// has read. No file above 100 MiB, no more than 512 MiB in one look, and no look once that much is
// kept, so that nobody's disk fills up. What Git LFS copies goes with the look. The agent's notes
// in tmp/ are left out by name only where git does not ignore them: `git add` fails on the name of
// what it ignores, also of what it is told to leave out (seen with 2.43). A file in it is asked
// about, as tmp/ may not be there yet, or be a link.
constexpr std::string_view kRead = R"sh(
export GIT_OPTIONAL_LOCKS=0 # a submodule's index is not refreshed
top=$(git rev-parse --show-toplevel) && cd "$top" || exit
marks='^([a-zS] |. 160000 )' sparse=
[ "$(git config --type=bool core.sparseCheckout)" != true ] ||
    marks='^([a-z] |[^S] 160000 )' sparse=--sparse
mine="$0/index.$$"
set -- -c core.fsmonitor=false -c core.hooksPath=/dev/null -c core.splitIndex=false \
    -c core.compression=0 -c core.safecrlf=false -c lfs.storage="$mine.lfs"
marks=$(git "$@" ls-files -s -v | grep -E "$marks" | cut -c 1-8 | sort -u)
umask 077; mkdir -p "$0/objects" || exit
find "$0" '(' -name 'tmp_*' -o -name 'index.*' ')' -cmin +1 -exec rm -rf {} + # of a look cut short
[ "$(du -sk "$0" | cut -f 1)" -lt 524288 ] || exit 90
ulimit -f 204800; trap '' XFSZ # else the limit kills git, and that dumps a core
real=$(git rev-parse --git-path index)
trap 'rm -rf "$mine" "$mine.lock" "$mine.lfs"' EXIT
[ ! -e "$real" ] || cp -p "$real" "$mine" || exit
GIT_ALTERNATE_OBJECT_DIRECTORIES=$(git rev-parse --git-path objects)
export GIT_ALTERNATE_OBJECT_DIRECTORIES GIT_OBJECT_DIRECTORY="$0/objects" GIT_INDEX_FILE="$mine"
sum=$(git "$@" ls-files -z -m -o --exclude-standard -- . ':(exclude)tmp' |
    xargs -0 stat -c %s -- 2>/dev/null | # none of those that are gone
    awk '{ sum += $1 } END { printf "%.0f", sum }')
[ "${sum:-0}" -lt 536870912 ] || exit 90
notes=':(exclude)tmp'
if git "$@" check-ignore -q tmp/x 2>/dev/null || git "$@" check-ignore -q tmp; then notes=; fi
git "$@" add -A $sparse -- . ${notes:+"$notes"} || exit
case $marks in
*160000*) git "$@" diff-files --quiet --ignore-submodules=untracked || exit 91 ;;
esac
case $marks in
*[a-zS]*) exit 92 ;;
esac
tree=$(git "$@" write-tree --missing-ok) && printf '%s\0%s\0' "$top" "$tree")sh";

constexpr std::string_view kChanged = R"sh(
GIT_ALTERNATE_OBJECT_DIRECTORIES=$(git rev-parse --git-path objects)
export GIT_ALTERNATE_OBJECT_DIRECTORIES GIT_OBJECT_DIRECTORY="$0/objects"
exec git diff-tree -r -z --no-renames --name-only "$1" "$2")sh";

constexpr std::string_view kCommitted = R"sh(exec git ls-tree -r -z --name-only -- HEAD "$@")sh";

std::string_view cut(std::string_view& rest) {
    const auto at = rest.find('\0');
    const auto out = rest.substr(0, at);
    rest.remove_prefix(at == rest.npos ? rest.size() : at + 1);
    return out;
}

bool out_of_time(const Patience& patience) {
    return patience.stop.stop_requested() || std::chrono::steady_clock::now() >= patience.until;
}

std::string gave_up(const Patience& patience) {
    return patience.stop.stop_requested()
               ? "lol was stopped first"
               : std::format("git did not read the files within {}", kLookBound);
}

std::string why(const CommandResult& ran) {
    if (ran.err.contains("not a git repository")) {
        return "this folder is not in a git repository";
    }
    if (ran.err.contains("ile too large")) { // git's words, or Git LFS's
        return "a file above 100 MB changed";
    }
    switch (ran.exit) {
    case 127:
        return "git is not installed";
    case 90:
        return "more than 512 MB of files changed in this session";
    case 91:
        return "a submodule has changes of its own";
    case 92:
        return "git was told not to look at some files here (assume-unchanged or skip-worktree)";
    default:
        return std::format("git could not tell ({})", agent::first_line(ran.err, 120));
    }
}

} // namespace

Told<std::string> GitTrees::run(std::string_view script,
                                std::vector<std::string> args,
                                const fs::path& dir,
                                const Patience& patience) const {
    if (out_of_time(patience)) {
        return std::unexpected(gave_up(patience));
    }
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(
        patience.until - std::chrono::steady_clock::now());
    auto owner = owner_;
    owner.stop = patience.stop;
    args.insert(args.begin(),
                {"sh", "-c", "export LC_ALL=C\n" + std::string{script}, store_.string()});
    const auto ran = run_command(args, dir, left, owner);
    if (!ran) {
        return std::unexpected(out_of_time(patience) ? gave_up(patience) : ran.error());
    }
    if (ran->exit != 0) {
        return std::unexpected(why(*ran));
    }
    if (ran->truncated) {
        return std::unexpected(std::string{"too many files changed"});
    }
    return ran->out;
}

Told<TreePrint> GitTrees::read(const fs::path& dir, const Patience& patience) {
    std::error_code ec;
    auto from = dir;
    while (!fs::is_directory(from, ec) && from.has_relative_path()) {
        from = from.parent_path();
    }
    const auto text = run(kRead, {}, from, patience);
    if (!text) {
        return std::unexpected(text.error());
    }
    std::string_view rest = *text;
    TreePrint out{.top = cut(rest)};
    out.tree = cut(rest);
    return out;
}

Told<Files>
GitTrees::changed(const TreePrint& from, const TreePrint& to, const Patience& patience) {
    if (from.top != to.top) {
        return std::unexpected(std::string{"its checkout was made or removed since"});
    }
    if (from.tree == to.tree) {
        return Files{};
    }
    const auto text = run(kChanged, {from.tree, to.tree}, to.top, patience);
    if (!text) {
        return std::unexpected(text.error());
    }
    const agent::OwnOutput own; // it grows as lol prints
    Files out;
    for (std::string_view rest = *text; !rest.empty();) {
        const auto path = cut(rest);
        if (!path.starts_with("tmp/") && !own.holds(to.top / path)) { // nor the agent's notes
            out.emplace(path);
        }
    }
    return out;
}

Files GitTrees::committed(const fs::path& top, const Files& files, const Patience& patience) {
    constexpr std::ptrdiff_t kAsked = 200;
    std::vector<std::string> args;
    std::ranges::copy_n(
        files.begin(), std::min(kAsked, std::ssize(files)), std::back_inserter(args));
    const auto text = run(kCommitted, std::move(args), top, patience);
    Files out;
    for (std::string_view rest = text ? std::string_view{*text} : ""; !rest.empty();) {
        out.emplace(cut(rest));
    }
    return out;
}

} // namespace lol::app
