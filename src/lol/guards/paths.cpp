#include "lol/guards/guards.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <filesystem>
#include <format>
#include <optional>
#include <string_view>
#include <system_error>

namespace lol::guards {

namespace {

bool glob_match(std::string_view pattern, std::string_view name) {
    // '*' only; case-insensitive (Notes.md is as scratch as notes.md)
    std::size_t p = 0;
    std::size_t n = 0;
    std::size_t star = std::string_view::npos;
    std::size_t mark = 0;
    auto eq = [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) ==
               std::tolower(static_cast<unsigned char>(b));
    };
    while (n < name.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = n;
        } else if (p < pattern.size() && eq(pattern[p], name[n])) {
            ++p;
            ++n;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            n = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') {
        ++p;
    }
    return p == pattern.size();
}

} // namespace

std::optional<WriteRedirect> redirect_write(const std::filesystem::path& target,
                                            const Where& where) {
    if (where.repo_root.empty()) {
        return std::nullopt;
    }
    const auto t = target.lexically_normal();
    if (t.parent_path() != where.repo_root.lexically_normal()) {
        return std::nullopt;
    }
    std::error_code ec;
    if (std::filesystem::exists(t, ec)) {
        return std::nullopt; // an existing root file is the repo's own, not scratch
    }
    static constexpr std::array<std::string_view, 7> kScratch{
        "*.log", "notes*.md", "out.*", "output.*", "scratch*", "tmp*.*", "debug*.*"};
    const auto name = t.filename().string();
    if (std::ranges::none_of(kScratch, [&](std::string_view p) { return glob_match(p, name); })) {
        return std::nullopt;
    }
    // A source file goes where it was asked: `test_stats.py` or `debug.go` at the root is the
    // project's, or what the user wanted there. Only one named scratch or tmp is taken for scratch,
    // and only where no source of its kind lies.
    static constexpr std::array<std::string_view, 24> kSource{
        ".go",  ".py", ".rs",    ".c",   ".cc",  ".cpp",  ".h",   ".hpp",
        ".js",  ".ts", ".tsx",   ".jsx", ".rb",  ".java", ".kt",  ".swift",
        ".php", ".cs", ".scala", ".ex",  ".exs", ".lua",  ".zig", ".sh"};
    const auto ext = t.extension().string();
    if (std::ranges::find(kSource, ext) != kSource.end()) {
        if (!glob_match("scratch*", name) && !glob_match("tmp*", name)) {
            return std::nullopt;
        }
        for (const auto& entry : std::filesystem::directory_iterator(where.repo_root, ec)) {
            if (entry.path().extension() == ext && entry.is_regular_file(ec)) {
                return std::nullopt;
            }
        }
    }
    auto to = where.repo_root / "tmp" / "lol" / name;
    return WriteRedirect{
        .path = to,
        .note = std::format("{} looks like scratch, so it went to {} instead of the repo root "
                            "(keep the root lean; scratch lives in tmp/lol/)",
                            name,
                            to.string())};
}

} // namespace lol::guards
