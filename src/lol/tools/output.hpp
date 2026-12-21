#pragma once

// Bounded capture of a child's output (16 § Memory "tool output never fully in RAM"): a head
// buffer, a tail ring and, from the first overflow on, the whole sanitized stream appended to a log
// file. Sanitizing happens before any cut: ANSI escapes stripped, `\r` redraws collapsed to their
// final segment, stray control bytes dropped, binary output detected by git's NUL-in-8-KiB rule.

#include "lol/tools/fs.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace lol::tools {

// Where a text handed to OutputCapture::on_line sits in its line.
struct LineEdges {
    bool starts = true; // the text begins at the line's start
    bool ends = true;   // the text runs to the line's end
};

class OutputCapture {
public:
    struct Limits {
        std::size_t head_bytes = 8UZ * 1024;
        std::size_t tail_bytes = 50UZ * 1024;
        std::size_t tail_lines = 2000;
        std::size_t novelty_window = 256; // a line is "new" if its hash is not among the last N
        bool always_spill = false;        // log from the first byte (background tasks)
        bool fresh_log = false; // never append to a log that exists: take `<stem>.<n>.log` instead
    };

    explicit OutputCapture(std::filesystem::path spill_path);
    OutputCapture(std::filesystem::path spill_path, Limits limits);
    OutputCapture(const OutputCapture&) = delete;
    OutputCapture& operator=(const OutputCapture&) = delete;
    OutputCapture(OutputCapture&&) noexcept;
    OutputCapture& operator=(OutputCapture&&) noexcept;
    ~OutputCapture();

    // Feeds raw bytes; true when at least one completed line was new, or the unfinished line grew
    // past what the last completed line already said (the silence detector's signal: a loop
    // printing the same line forever, in one chunk or several, or a spinner, is silence; progress
    // dots are not).
    bool feed(std::string_view raw);
    // Flushes the partial last line (call once the child's output ended).
    void finish();

    // Called with each completed line as the model would see it (cleaned, before any cut). A line
    // longer than 64 KiB is never held whole: it comes in pieces as it is read, each piece led by
    // the last 1 KiB of the one before, so a short marker on a seam is still seen whole. `edges`
    // says whether the text starts and ends the line (a piece's end is no line end: `READY$` must
    // not match there).
    void on_line(std::function<void(std::string_view, LineEdges edges)> fn) {
        on_line_ = std::move(fn);
    }

    // Opens the log now and writes every line held so far: a job moved to the background
    // announces its log path, which must then exist and hold the whole output.
    void start_spill();

    // Model-visible text: everything when it fits, else head + "… N lines elided; full output:
    // <path>" + tail.
    [[nodiscard]] std::string render() const;
    // Where the whole output is, or why there is no log: binary output is never logged.
    [[nodiscard]] std::string log_note() const;
    // The last max_lines lines (≤ max_bytes), for a background task's wake-up reminder.
    [[nodiscard]] std::string tail_text(std::size_t max_lines, std::size_t max_bytes) const;

    [[nodiscard]] bool truncated() const { return elided_lines_ > 0 || cut_line_; }

    [[nodiscard]] bool binary() const { return binary_; }

    [[nodiscard]] std::uint64_t raw_bytes() const { return raw_bytes_; }

    [[nodiscard]] std::uint64_t lines() const { return line_count_; }

    [[nodiscard]] bool spilled() const { return static_cast<bool>(spill_); }

    [[nodiscard]] const std::filesystem::path& spill_path() const { return spill_path_; }

    // Non-empty when the full log could not be written (reported in render(), never swallowed).
    [[nodiscard]] const std::string& spill_error() const { return spill_error_; }

private:
    void sanitize(std::string_view raw);
    void end_line();
    void push_line(std::string line, bool to_spill);
    void spill_partial();
    void line_piece(bool ends);
    void overflow_to_disk();
    void flush_spill();
    void write_spill(std::string_view text);
    [[nodiscard]] bool novel(std::string_view line);

    // Ordered large to small (clang-analyzer optin.performance.Padding).
    std::filesystem::path spill_path_;
    Limits limits_;
    std::string line_; // the line being assembled, carried across chunks
    // A line longer than kMaxPartialLine: its first chunk (kept in RAM, cut like any long line);
    // the whole line goes to the spill in pieces, with no newline invented between them.
    std::string partial_head_;
    std::string seam_;      // on_line: the last bytes of the piece before, for the next one
    std::string last_line_; // the last completed line (its first kMaxLineInRam bytes)
    std::vector<std::string> head_;
    std::deque<std::string> tail_;
    std::deque<std::uint64_t> recent_; // hashes of recent lines (novelty)
    std::function<void(std::string_view, LineEdges)> on_line_;
    UniqueFd spill_;
    std::string spill_buf_; // written out by flush_spill() at the end of feed() and finish()
    std::string spill_error_;
    std::size_t head_size_ = 0;
    std::size_t tail_size_ = 0;
    std::uint64_t elided_lines_ = 0;
    std::uint64_t first_elided_line_ = 0; // 1-based line number where the gap starts
    std::uint64_t raw_bytes_ = 0;
    std::uint64_t line_count_ = 0;
    // The unfinished line's longest length at the end of a feed: growing past it is progress
    // (test dots), an overwrite that does not reach past it is not (a spinner).
    std::size_t reach_ = 0;
    std::size_t back_to_ = std::string::npos; // a backspace moved the cursor here; npos: at end

    // sanitizer state, carried across chunks
    enum class Esc : std::uint8_t { none, esc, csi, osc, osc_esc, charset };
    Esc esc_ = Esc::none;
    bool pending_cr_ = false;
    bool head_full_ = false;
    bool cut_line_ = false;
    bool binary_ = false;
    bool saw_novel_ = false;
    bool partial_ = false; // line_ continues a line whose start is already in the spill
};

} // namespace lol::tools
