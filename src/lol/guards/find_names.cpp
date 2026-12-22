#include "lol/guards/find_names.hpp"

#include <fnmatch.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <string_view>
#include <utility>

namespace lol::guards {

namespace fs = std::filesystem;

namespace {

bool is_one_of(std::span<const std::string_view> words, std::string_view word) {
    return std::ranges::contains(words, word);
}

} // namespace

FindNames::FindNames(std::span<const std::string> args) {
    static constexpr std::array<std::string_view, 3> kNext{"-o", "-or", ","};
    static constexpr std::array<std::string_view, 2> kNot{"!", "-not"};
    static constexpr std::array<std::string_view, 2> kLast{"-name", "-iname"};
    static constexpr std::array<std::string_view, 4> kWhole{
        "-path", "-ipath", "-wholename", "-iwholename"};
    static constexpr std::array<std::string_view, 13> kDoes{"-print",
                                                            "-print0",
                                                            "-printf",
                                                            "-fprint",
                                                            "-fprint0",
                                                            "-fprintf",
                                                            "-ls",
                                                            "-fls",
                                                            "-delete",
                                                            "-exec",
                                                            "-execdir",
                                                            "-ok",
                                                            "-okdir"};
    std::size_t k = 0;
    // Options stand before the starts: `find -L src`, `find -E .`, `find -- src`.
    while (k < args.size() && args[k].size() > 1 && args[k][0] == '-' &&
           (args[k] == "--" || args[k].starts_with("-O") ||
            (args[k].size() == 2 && std::string_view("HLPDEXdsx").contains(args[k][1])))) {
        follows_ = follows_ || args[k] == "-L";
        k += args[k] == "-D" ? 2U : 1U;
    }
    for (; k < args.size() && !args[k].starts_with('-') && args[k] != "(" && args[k] != "!" &&
           args[k] != ",";
         ++k) {
        starts_.push_back(args[k]);
    }
    if (starts_.empty()) {
        starts_.emplace_back(".");
    }
    bool turned = false;
    for (; k < args.size(); ++k) {
        const std::string_view a = args[k];
        follows_ = follows_ || a == "-follow";
        turned = turned || is_one_of(kNot, a);
        if (is_one_of(kNext, a)) {
            either_.emplace_back();
        } else if (is_one_of(kDoes, a)) {
            // Printed by now, whatever names come after it.
            auto by_now = either_.back();
            either_.push_back(std::move(by_now));
        } else if (k + 1 == args.size()) {
            break;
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

bool FindNames::may_take(const std::string& start,
                         const fs::path& top,
                         const fs::path& file) const {
    const auto below = file.lexically_relative(top);
    if (below.empty() || *below.begin() == "..") {
        return false;
    }
    const bool exact = spelled(start);
    fs::path at = exact ? start : "";
    if (exact && may_print(at)) {
        return true;
    }
    int depth = 0;
    return std::ranges::any_of(below, [&](const fs::path& part) {
        if (part.empty() || part == ".") {
            return false; // a directory's last slash, or the start itself
        }
        at /= part;
        return (!exact || ++depth <= deepest_) && may_print(at, exact);
    });
}

} // namespace lol::guards
