#pragma once

// Bounded capture of a child's output (16 § Memory "tool output never fully in RAM"): its first
// lines, its last ones, the lines between them that tell of a failure and, from the first overflow
// on, the whole sanitized stream appended to a log file. One pass, whatever the size. Sanitizing
// happens before any cut: ANSI escapes stripped, `\r` redraws collapsed to their final segment,
// stray control bytes dropped, binary output detected by git's NUL-in-8-KiB rule. A line over 4 KiB
// is shown as its start and its end.

#include "lol/tools/fs.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lol::config {
class Scrubber;
} // namespace lol::config

namespace lol::tools {

// Whether a line of a log says that something went wrong: `error:`, `TypeError`, `2 failed`,
// `--- FAIL`, `panicked`, `assertion`, `✗`. Not a count of none (`0 failed`), a flag (`-Werror`),
// nor a name that holds the word (`error.cpp.o`, `test_error_codes`).
[[nodiscard]] bool tells_failure(std::string_view line);
// Whether it names a place in a file: `src/a.cpp:12`, `(tests/b.py:40)`.
[[nodiscard]] bool names_place(std::string_view line);

class OutputCapture {
public:
    // The head and the tail together stay under one result's cap (executor.hpp), with room for
    // the failure lines: past it the executor would cut them once more, to 10 KB.
    struct Limits {
        std::size_t head_bytes = 6UZ * 1024;
        std::size_t tail_bytes = 20UZ * 1024;
        std::size_t tail_lines = 500;
        // The log's: a loop gone wild must not fill the disk.
        std::uint64_t log_bytes = std::uint64_t{1} << 30U;
        bool always_spill = false; // log from the first byte (background tasks)
        bool fresh_log = false; // never append to a log that exists: take `<stem>.<n>.log` instead
    };

    explicit OutputCapture(std::filesystem::path spill_path);
    OutputCapture(std::filesystem::path spill_path, Limits limits);
    OutputCapture(const OutputCapture&) = delete;
    OutputCapture& operator=(const OutputCapture&) = delete;
    // What was moved from is only assigned to, or destroyed.
    OutputCapture(OutputCapture&&) noexcept;
    OutputCapture& operator=(OutputCapture&&) noexcept;
    ~OutputCapture();

    // Whose keys no cut goes through, asked at each cut; unset: the key shapes alone. Before the
    // first feed().
    void scrub_with(std::function<const config::Scrubber*()> known) { known_ = std::move(known); }

    // Feeds raw bytes; true when at least one completed line was new, or the unfinished line grew
    // past what the last completed line already said (the silence detector's signal: a loop
    // printing the same line forever, in one chunk or several, or a spinner, is silence; progress
    // dots are not).
    bool feed(std::string_view raw);
    // Flushes the partial last line (call once the child's output ended). Nothing is fed after it.
    void finish();

    // Called with each completed line as the model would see it (cleaned, before any cut). A line
    // longer than longest_line() is never held whole, so it is never passed: a ready line is short,
    // and a piece of a longer one would fake a line start or end to `^`, `$`, `\A` and `\z`.
    void on_line(std::function<void(std::string_view)> fn) { on_line_ = std::move(fn); }

    // The line as far as it goes, without its break: a prompt, or what a last `\r` left standing.
    // Empty for none, and for one whose start is no longer held (see on_line).
    [[nodiscard]] std::string_view unfinished() const {
        return partial_ ? std::string_view() : std::string_view(line_);
    }

    // Whether a key goes on in that line, or the one that on_line() gives, from the lines above, or
    // may go on below it: by that line alone nobody would know it.
    [[nodiscard]] bool in_key() const;

    // Opens the log now and writes every line held so far: a job moved to the background
    // announces its log path, which must then exist and hold the whole output.
    void start_spill();

    // Model-visible text: everything when it fits, else the head, "… N lines elided (from line L
    // of the log)", the tail and the log's path. `failed`: with the lines of the gap that say what
    // went wrong, by their number.
    [[nodiscard]] std::string render(bool failed = false) const;
    // Where the whole output is, or why there is no log: binary output is never logged.
    [[nodiscard]] std::string log_note() const;
    // The last max_lines lines (≤ max_bytes, and 4 KiB: as far back a key is known by what is
    // held), for a background task's wake-up reminder.
    [[nodiscard]] std::string tail_text(std::size_t max_lines, std::size_t max_bytes) const;
    // The first lines that tell of a failure, but for the last `shown` lines (tail_text's), each as
    // `  <number>: <line>`; empty: none.
    [[nodiscard]] std::string failures_before(std::size_t shown, std::size_t max_lines) const;

    [[nodiscard]] bool truncated() const { return elided_lines_ > 0 || cut_line_; }

    [[nodiscard]] bool binary() const { return binary_; }

    [[nodiscard]] std::uint64_t raw_bytes() const { return raw_bytes_; }

    [[nodiscard]] std::uint64_t lines() const { return line_count_; }

    [[nodiscard]] bool spilled() const { return logs_; }

    [[nodiscard]] const std::filesystem::path& spill_path() const { return spill_path_; }

    // Non-empty when the full log could not be written (reported in render(), never swallowed).
    [[nodiscard]] const std::string& spill_error() const { return spill_error_; }

private:
    void sanitize(std::string_view raw);
    [[nodiscard]] bool in_escape(unsigned char c);
    // From how long on a line is no longer held whole: 64 KiB, or so far that no key reaches from
    // its start, or from a line above, to what is kept of its end.
    [[nodiscard]] std::size_t longest_line() const;
    void end_line();

    [[nodiscard]] const config::Scrubber* known() const { return known_ ? known_() : nullptr; }

    // tail_ and the unfinished line as it is shown: a key may end on that.
    [[nodiscard]] std::string held() const;
    // The line that is assembled as it is held and shown: one over kMaxLineInRam as its start and
    // its end, as what went wrong is as often in the end (one line of JSON with the error last). A
    // key that goes on in it from a line above, or may go on below, stays whole: by the part that
    // a cut leaves nobody would know it.
    [[nodiscard]] std::string shown_line() const;
    [[nodiscard]] std::string line_start() const;
    // What stands in front of it, as far as a key can go on from there. None: no key goes over
    // several lines here.
    [[nodiscard]] std::optional<std::string> above_line() const;
    // What goes on behind head_, and what stands in front of tail_, as far as a key can.
    [[nodiscard]] std::string below_head() const;

    [[nodiscard]] const std::string& above_tail() const {
        return elided_lines_ == 0 ? head_ : before_;
    }

    // head_ and held() without the lines of a key that goes over what was let go.
    [[nodiscard]] std::string shown_head() const;
    [[nodiscard]] std::string shown_tail() const;
    void push_line(std::string_view line); // with its newline
    void trim_tail();
    void spill_partial();
    void keep_partial_end();
    void overflow_to_disk();
    void flush_spill();
    void write_spill(std::string_view text);
    [[nodiscard]] bool novel(std::string_view line);

    // A line that tells of a failure, by its number.
    struct Failure {
        std::uint64_t number = 0;
        std::string line;
    };

    // The first of each kind: those that name a place in a file say more than the rest.
    struct Failures {
        std::vector<Failure> placed;
        std::vector<Failure> others;

        // Those of the first `size` bytes of `held`, whose first line has the number `first`; none
        // of a key that goes over several lines. `above`: what stands in front of it.
        void look(std::string_view above,
                  std::string_view held,
                  std::size_t size,
                  std::uint64_t first,
                  const config::Scrubber* known);
        [[nodiscard]] std::string text(std::size_t max_lines) const;
    };

    // Those of the lines let go that were not looked at yet, up to `until` in `text`: before_, and
    // what comes behind it. Not at once as they go: a line of a key is known by its other lines.
    void look_on(Failures& all, std::string_view text, std::size_t until) const;

    static constexpr std::size_t kNovelty = 256; // a line is new if it is not among the last N

    // Ordered large to small (clang-analyzer optin.performance.Padding).
    std::array<std::uint64_t, kNovelty> recent_{}; // hashes of the last new lines, a ring
    std::array<std::uint16_t, 2048> buckets_{};    // how many of them have these low bits
    std::filesystem::path spill_path_;
    Limits limits_;
    std::string line_; // the line being assembled, carried across chunks
    // A line longer than longest_line(): its start as it is shown, and its end with what tells
    // whether the cut before it goes through a key. The whole line goes to the spill in pieces,
    // with no newline invented between them.
    std::string partial_head_;
    std::string partial_end_;
    std::string last_line_;  // the last completed line; its start, where it was let go of in pieces
    std::string head_;       // whole lines, each with its newline
    std::string tail_;       // the same: what came after them, less what was let go
    Failures gone_;          // of the lines let go, as far as they were looked at (look_on)
    std::string after_;      // the first of them, as far as a key goes on (below_head)
    std::string before_;     // the head and them, the last, as far back as one starts (above_tail)
    std::size_t looked_ = 0; // where in it the first line starts that was not looked at
    std::function<void(std::string_view)> on_line_;
    std::function<const config::Scrubber*()> known_;
    UniqueFd spill_;
    std::string spill_buf_; // written out by flush_spill() at the end of feed() and finish()
    std::string spill_error_;
    std::uint64_t head_lines_ = 0;
    std::uint64_t tail_lines_ = 0;
    std::uint64_t elided_lines_ = 0;
    std::uint64_t looked_lines_ = 0; // with the head's: how many stand in front of looked_
    std::uint64_t raw_bytes_ = 0;
    std::uint64_t line_count_ = 0;
    std::uint64_t logged_ = 0;
    std::uint64_t new_lines_ = 0; // so far: where recent_ goes on
    // The unfinished line's longest length at the end of a feed: growing past it is progress
    // (test dots), an overwrite that does not reach past it is not (a spinner).
    std::size_t reach_ = 0;
    std::size_t back_to_ = std::string::npos; // a backspace moved the cursor here; npos: at end

    // sanitizer state, carried across chunks
    enum class Esc : std::uint8_t { none, esc, csi, string, string_esc };
    Esc esc_ = Esc::none;
    bool pending_cr_ = false;
    bool head_full_ = false;
    bool cut_line_ = false;
    bool logs_ = false; // the log was opened: it has everything from the first byte on
    bool finished_ = false;
    bool binary_ = false;
    bool saw_novel_ = false;
    bool partial_ = false; // line_ continues a line whose start is already in the spill
};

} // namespace lol::tools
