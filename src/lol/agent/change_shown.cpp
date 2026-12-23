#include "lol/agent/change_shown.hpp"

#include "lol/guards/guards.hpp"

#include <algorithm>
#include <format>
#include <ranges>
#include <vector>

namespace lol::agent {

namespace {

constexpr std::string_view kHeader = "diff --git ";
// Up to this much of a test file is shown as it is: whether a test runs the command itself or the
// code behind it, no name tells.
constexpr std::size_t kTestsWhole = 2000;

// One file of a diff.
struct Part {
    std::string path{};
    std::string_view hunks{}; // from the first `@@` on; empty: binary, a mode, a deletion
    std::string shown{};      // as the judge reads it
    std::string_view what{};  // ` (new)`, ` (deleted)`, ` (binary)`
    bool fits = false;
};

// The next file of `diff`, which moves past it. A line of a file never starts like a header: it
// has a mark of its own before it.
std::string_view next_part(std::string_view& diff) {
    const auto next = diff.find(std::format("\n{}", kHeader));
    const auto part = diff.substr(0, next == diff.npos ? diff.size() : next + 1);
    diff.remove_prefix(part.size());
    return part;
}

std::string named(const std::vector<std::string>& tests) {
    constexpr std::size_t kNamed = 60;
    std::string out;
    for (const auto& test : tests | std::views::take(kNamed)) {
        out += (out.empty() ? "" : ", ") + test;
    }
    if (tests.size() > kNamed) {
        out += std::format(" and {} more", tests.size() - kNamed);
    }
    return out;
}

Part read_part(std::string_view text) {
    Part part;
    const auto head = text.substr(0, text.find("\n@@ "));
    part.hunks = text.substr(std::min(text.size(), head.size() + 1));
    const auto first = head.substr(0, head.find('\n'));
    const auto name = first.rfind(" b/");
    part.path = first.substr(name == first.npos ? kHeader.size() : name + 3);
    part.what = head.contains("\nnew file mode")       ? " (new)"
                : head.contains("\ndeleted file mode") ? " (deleted)"
                : head.contains("\nBinary files ")     ? " (binary)"
                                                       : "";
    // Shown every line of long tests, a judge reviews them; that each case is there is enough.
    if (const auto tests = guards::tests_added(text);
        !tests.empty() && part.hunks.size() > kTestsWhole) {
        part.shown = std::format("--- {}{}: {} test{} added: {}\n",
                                 part.path,
                                 part.what,
                                 tests.size(),
                                 tests.size() == 1 ? "" : "s",
                                 named(tests));
    } else {
        part.shown = std::format("--- {}{}\n{}", part.path, part.what, quoted_output(part.hunks));
    }
    return part;
}

} // namespace

std::string quoted_output(std::string_view output) {
    std::string out;
    while (!output.empty()) {
        const auto line = output.substr(0, output.find('\n'));
        output.remove_prefix(std::min(output.size(), line.size() + 1));
        out += std::format("  | {}\n", line);
    }
    return out;
}

std::string new_file_diff(std::string_view path, std::string_view text) {
    std::string out;
    std::size_t lines = 0;
    while (!text.empty()) {
        const auto line = text.substr(0, text.find('\n'));
        text.remove_prefix(std::min(text.size(), line.size() + 1));
        out += std::format("+{}\n", line);
        ++lines;
    }
    return std::format("{0}a/{1} b/{1}\nnew file mode 100644\n--- /dev/null\n+++ b/{1}\n"
                       "@@ -0,0 +1,{2} @@\n{3}",
                       kHeader,
                       path,
                       lines,
                       out);
}

std::string change_shown(std::string_view diff, std::size_t room) {
    std::vector<Part> parts;
    while (!diff.empty()) {
        const auto text = next_part(diff);
        if (text.starts_with(kHeader)) {
            parts.push_back(read_part(text));
        }
    }
    std::vector<Part*> by_size;
    for (auto& part : parts) {
        by_size.push_back(&part);
    }
    std::ranges::stable_sort(by_size, {}, [](const Part* part) { return part->shown.size(); });
    for (auto* part : by_size) {
        part->fits = part->shown.size() <= room;
        room -= part->fits ? part->shown.size() : 0;
    }
    std::string out;
    for (const auto& part : parts) {
        out += part.fits ? part.shown
                         : std::format("--- {}{}: left out, no room\n", part.path, part.what);
    }
    return out;
}

} // namespace lol::agent
