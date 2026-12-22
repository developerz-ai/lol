#pragma once

// A unified diff read a line at a time, for the scans that need one: secrets and loosened gates.
// Internal to src/lol/guards.

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace lol::guards {

struct DiffLine {
    std::string_view file;
    std::uint64_t line = 0; // new-file line; for '-' the one that stands where it was
    char kind = ' ';        // '+', '-'
    std::string_view text;
};

struct FileHeader {
    std::string path;
    bool deleted = false;
    bool added = false; // new in this diff, not a change of a file git already has
};

// A path as git prints it in a diff header: plain, or C-quoted when it holds a byte outside
// printable ASCII, a quote or a backslash ("caf\303\251/.env" with core.quotePath, the default).
[[nodiscard]] std::string git_path(std::string_view p);

// A test file, by its path: `tests/test_rates.py`, `src/a.spec.ts`, `parser_test.go`,
// `CalcTests.swift`; not `latest.c`, `testimonials.js` or `special.ts`.
[[nodiscard]] bool test_file(std::string_view path);

// "-a,b" / "+c,d" → (start, count); a missing count is 1.
[[nodiscard]] std::pair<std::uint64_t, std::uint64_t> hunk_range(std::string_view s);

// Reads a unified diff one line at a time: on_line for every added/removed line, on_file for every
// file the diff touches. Hunk line counts are tracked, so an added "++ x" or a removed "-- sql
// comment" inside a hunk is never mistaken for a file header. Holds one file header, nothing else,
// so a diff of any size streams through it.
template <typename OnLine, typename OnFile>
class DiffReader {
public:
    DiffReader(OnLine on_line, OnFile on_file)
        : on_line_(std::move(on_line)), on_file_(std::move(on_file)) {}

    void line(std::string_view line) {
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (old_left_ > 0 || new_left_ > 0) {
            const char k = line.empty() ? ' ' : line.front();
            const auto text = line.empty() ? line : line.substr(1);
            if (k == '+') {
                on_line_(
                    DiffLine{.file = file_.path, .line = next_new_++, .kind = '+', .text = text});
                new_left_ -= new_left_ > 0 ? 1 : 0;
            } else if (k == '-') {
                on_line_(
                    DiffLine{.file = file_.path, .line = next_new_, .kind = '-', .text = text});
                old_left_ -= old_left_ > 0 ? 1 : 0;
            } else if (k == ' ') {
                ++next_new_;
                new_left_ -= new_left_ > 0 ? 1 : 0;
                old_left_ -= old_left_ > 0 ? 1 : 0;
            }
            return; // "\\ No newline at end of file" and friends
        }
        if (line.starts_with("diff --git ")) {
            flush();
            const bool quoted = line.ends_with('"');
            const auto b = line.rfind(quoted ? " \"b/" : " b/");
            file_.path = b == std::string_view::npos
                             ? std::string()
                             : git_path(quoted ? "\"" + std::string(line.substr(b + 4))
                                               : std::string(line.substr(b + 3)));
            have_file_ = true;
        } else if (line.starts_with("+++ ") || line.starts_with("--- ")) {
            const bool now = line.front() == '+';
            auto field = line.substr(4);
            if (field.ends_with('\t')) {
                field.remove_suffix(1); // git ends an unquoted path holding a space with a tab
            }
            auto p = git_path(field);
            if (p == "/dev/null") {
                (now ? file_.deleted : file_.added) = true;
            } else { // of a deleted file only the old name is there
                if (p.starts_with(now ? "b/" : "a/")) {
                    p.erase(0, 2);
                }
                file_.path = std::move(p);
                have_file_ = true;
            }
        } else if (line.starts_with("deleted file mode")) {
            file_.deleted = true;
        } else if (line.starts_with("new file mode")) {
            file_.added = true;
        } else if (line.starts_with("@@ -")) {
            const auto space = line.find(' ', 4);
            const auto plus = line.find(" +", 3);
            if (space == std::string_view::npos || plus == std::string_view::npos) {
                return;
            }
            const auto end_plus = line.find(' ', plus + 2);
            const auto old_range = hunk_range(line.substr(4, space - 4));
            const auto new_range = hunk_range(line.substr(plus + 2, end_plus - (plus + 2)));
            next_new_ = new_range.first;
            old_left_ = old_range.second;
            new_left_ = new_range.second;
        }
    }

    void finish() { flush(); }

    // The file the next line belongs to, and the new-file number of the next added line.
    [[nodiscard]] const std::string& file() const noexcept { return file_.path; }

    [[nodiscard]] std::uint64_t next_line() const noexcept { return next_new_; }

private:
    void flush() {
        if (have_file_) {
            on_file_(file_);
        }
        file_ = {};
        have_file_ = false;
    }

    OnLine on_line_;
    OnFile on_file_;
    FileHeader file_;
    bool have_file_ = false;
    std::uint64_t next_new_ = 0;
    std::uint64_t old_left_ = 0;
    std::uint64_t new_left_ = 0;
};

// The whole diff through a DiffReader.
template <typename OnLine, typename OnFile>
void walk_diff(std::string_view diff, OnLine on_line, OnFile on_file) {
    DiffReader reader(std::move(on_line), std::move(on_file));
    while (!diff.empty()) {
        const auto nl = diff.find('\n');
        reader.line(diff.substr(0, nl));
        diff = nl == std::string_view::npos ? std::string_view{} : diff.substr(nl + 1);
    }
    reader.finish();
}

} // namespace lol::guards
