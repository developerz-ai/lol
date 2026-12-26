#include "lol/guards/find_names.hpp"

#include "lol/guards/expand.hpp"

#include <fnmatch.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <string_view>
#include <system_error>
#include <utility>

namespace lol::guards {

namespace fs = std::filesystem;

namespace {

bool is_one_of(std::span<const std::string_view> words, std::string_view word) {
    return std::ranges::contains(words, word);
}

} // namespace

FindNames::FindNames(std::span<const std::string> args, const fs::path& dir) {
    std::size_t k = 0;
    // Options stand before the starts: `find -L src`, `find -E .`, `find -- src`.
    while (k < args.size() && args[k].size() > 1 && args[k][0] == '-' &&
           (args[k] == "--" || args[k].starts_with("-O") ||
            (args[k].size() == 2 && std::string_view("HLPDEXdsx").contains(args[k][1])))) {
        enters_ = enters_ || args[k] == "-H";
        follows_ = follows_ || args[k] == "-L";
        k += args[k] == "-D" ? 2U : 1U;
    }
    follows_ = follows_ || std::ranges::contains(args, "-follow");
    known_ = !std::ranges::contains(args, "-files0-from");
    const auto rest = args.subspan(std::min(k, args.size()));
    const auto tests = std::ranges::find_if(rest, [](const std::string& a) {
        return a.starts_with('-') || a == "(" || a == "!" || a == ",";
    });
    for (const auto& word : std::ranges::subrange(rest.begin(), tests)) {
        start(word, dir);
    }
    if (tests == rest.begin()) {
        start(".", dir);
    }
    read(std::span(tests, rest.end()));
}

void FindNames::start(const std::string& word, const fs::path& dir) {
    const auto each = unfolded(word);
    if (!each || word.find_first_of("$`") != word.npos) {
        known_ = false;
        return;
    }
    for (const auto& one : *each) {
        for (auto& as : globbed(one, dir)) {
            std::error_code ec;
            const auto at = dir / as;
            const bool link = at.has_filename() && fs::is_symlink(at, ec);
            if (link) { // without -H find prints the link and goes no further
                starts_.push_back(
                    {.as = as, .top = fs::weakly_canonical(at.parent_path(), ec) / at.filename()});
            }
            if (!link || enters_) {
                starts_.push_back({.as = std::move(as), .top = fs::weakly_canonical(at, ec)});
            }
        }
    }
}

void FindNames::read(std::span<const std::string> args) {
    static constexpr std::array<std::string_view, 3> kNext{"-o", "-or", ","};
    static constexpr std::array<std::string_view, 2> kNot{"!", "-not"};
    static constexpr std::array<std::string_view, 2> kLast{"-name", "-iname"};
    static constexpr std::array<std::string_view, 4> kWhole{
        "-path", "-ipath", "-wholename", "-iwholename"};
    static constexpr std::array<std::string_view, 6> kFormats{
        "%p\\n", "%p\\0", "%p\n", "'%p\\n'", "%p\\000", "%p"};
    // Those that print something else than the path, or run what may.
    static constexpr std::array<std::string_view, 5> kSays{
        "-ls", "-exec", "-execdir", "-ok", "-okdir"};
    static constexpr std::array<std::string_view, 7> kDoes{
        "-print", "-print0", "-fprint", "-fprint0", "-fprintf", "-fls", "-delete"};
    bool turned = false;
    bool either = false;
    bool directories = false;
    for (std::size_t k = 0; k < args.size(); ++k) {
        const std::string_view a = args[k];
        const bool more = k + 1 < args.size();
        if (is_one_of(kNot, a) && k + 2 < args.size() &&
            (is_one_of(kLast, args[k + 1]) || is_one_of(kWhole, args[k + 1]) ||
             args[k + 1] == "-type")) {
            k += 2; // `-not -path './venv/*'` only takes away: read past, like the other tests
            continue;
        }
        turned = turned || is_one_of(kNot, a);
        if (is_one_of(kNext, a)) {
            either = true;
            either_.emplace_back();
        } else if (is_one_of(kDoes, a) || is_one_of(kSays, a) || a == "-printf") {
            // Done by now, whatever names come after it.
            auto by_now = either_.back();
            either_.push_back(std::move(by_now));
            prints_paths_ = prints_paths_ && !is_one_of(kSays, a) &&
                            (a != "-printf" || (more && is_one_of(kFormats, args[k + 1])));
            deletes_ = deletes_ || (a == "-delete" && !directories);
        } else if (!more) {
            break;
        } else if (a == "-type") {
            directories = directories || args[k + 1] == "d";
        } else if (a == "-maxdepth") {
            const auto& most = args[++k];
            (void)std::from_chars(most.data(), most.data() + most.size(), deepest_);
        } else if (is_one_of(kLast, a) || is_one_of(kWhole, a)) {
            auto pattern = args[++k];
            if (const auto at = pattern.find_first_of("$`"); at != pattern.npos) {
                pattern.replace(at, pattern.npos, "*"); // only the shell knows the rest
            }
            either_.back().push_back({.whole = is_one_of(kWhole, a), .pattern = pattern});
        }
    }
    // -delete takes a directory only when it is empty, but which test it hangs on is not read.
    deletes_ = deletes_ || ((turned || either) && std::ranges::contains(args, "-delete"));
    if (turned) {
        either_.assign(1, {}); // what the names leave out
    }
}

bool FindNames::may_print(const fs::path& path, bool spelled) const {
    // Of `src/` find takes `src`.
    const auto last = path.has_filename() ? path.filename() : path.parent_path().filename();
    return std::ranges::any_of(either_, [&](const std::vector<Name>& all) {
        return std::ranges::all_of(all, [&](const Name& name) {
            // -iname too: one match too many refuses, never loses.
            return (name.whole && !spelled) || ::fnmatch(name.pattern.c_str(),
                                                         (name.whole ? path : last).c_str(),
                                                         FNM_CASEFOLD) == 0;
        });
    });
}

bool FindNames::may_take(const fs::path& file, const fs::path& root) const {
    const auto from = [&](const fs::path& top, fs::path at, bool spelled) {
        const auto below = file.lexically_relative(top);
        if (below.empty() || *below.begin() == "..") {
            return false;
        }
        if (spelled && may_print(at)) {
            return true;
        }
        int depth = 0;
        return std::ranges::any_of(below, [&](const fs::path& part) {
            if (part.empty() || part == ".") {
                return false; // a directory's last slash, or the start itself
            }
            at /= part;
            return (!spelled || ++depth <= deepest_) && may_print(at, spelled);
        });
    };
    // With -L a file may be reached by any name, and a start by its own: `find -L . -name .`.
    return (follows_ && from(root, {}, false)) ||
           std::ranges::any_of(starts_, [&](const Start& s) { return from(s.top, s.as, true); });
}

} // namespace lol::guards
