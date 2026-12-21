#include "lol/tools/output.hpp"

#include "lol/simd/simd.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/tools/state.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <format>
#include <system_error>
#include <utility>

namespace lol::tools {

namespace {

constexpr std::size_t kSniffBytes = 8UZ * 1024;      // git's buffer_is_binary window
constexpr std::size_t kMaxLineInRam = 4UZ * 1024;    // longer lines are cut in RAM, whole on disk
constexpr std::size_t kMaxPartialLine = 64UZ * 1024; // a newline-free stream is broken here
constexpr std::size_t kSpillBuffer = 64UZ * 1024;    // pending log bytes before a write(2)
constexpr int kMaxLogSuffix = 1000;                  // fresh_log: `<stem>.2.log` … then an error
constexpr std::size_t kSeam = 1024; // an over-long line's piece repeats this much of the last one

std::string cut_line(std::string line) {
    if (line.size() > kMaxLineInRam) {
        line.resize(simd::utf8_floor(line, kMaxLineInRam)); // never half a character
        line += " …[line cut]";
    }
    return line;
}

} // namespace

OutputCapture::OutputCapture(std::filesystem::path spill_path)
    : OutputCapture(std::move(spill_path), Limits{}) {
}

OutputCapture::OutputCapture(std::filesystem::path spill_path, Limits limits)
    : spill_path_(std::move(spill_path)), limits_(limits) {
    if (limits_.always_spill) {
        overflow_to_disk();
    }
}

OutputCapture::OutputCapture(OutputCapture&&) noexcept = default;
OutputCapture& OutputCapture::operator=(OutputCapture&&) noexcept = default;
OutputCapture::~OutputCapture() = default;

bool OutputCapture::feed(std::string_view raw) {
    saw_novel_ = false;
    if (raw.empty() || binary_) {
        raw_bytes_ += raw.size();
        return false;
    }
    if (raw_bytes_ < kSniffBytes) {
        const auto window = raw.substr(0, std::min(raw.size(), kSniffBytes - raw_bytes_));
        if (window.find('\0') != std::string_view::npos) {
            binary_ = true;
            raw_bytes_ += raw.size();
            head_.clear();
            tail_.clear();
            line_.clear();
            return true; // the first binary bytes are output too
        }
    }
    raw_bytes_ += raw.size();
    sanitize(raw);
    flush_spill(); // the log is read live (`read` on a running task), not only after finish()
    if (!pending_cr_ && line_.size() > reach_) {
        reach_ = line_.size();
        // `waiting` flushed before its newline, again and again, is a repeat, not progress
        if (!last_line_.starts_with(line_)) {
            saw_novel_ = true;
        }
    }
    return saw_novel_;
}

void OutputCapture::finish() {
    if (binary_) {
        return;
    }
    pending_cr_ = false;
    if (!line_.empty() || partial_) {
        end_line();
    }
    flush_spill();
}

void OutputCapture::start_spill() {
    if (spill_ || binary_) {
        return; // already logging (everything is in it), or binary (nothing to log)
    }
    // Opening the log writes every line held so far; a failure is kept in spill_error_ and
    // reported by render().
    overflow_to_disk();
    flush_spill();
}

void OutputCapture::sanitize(std::string_view raw) {
    std::size_t i = 0;
    while (i < raw.size()) {
        if (esc_ == Esc::none && !pending_cr_ && back_to_ == std::string::npos) {
            // Printable ASCII up to the next control, escape or non-ASCII byte: appended in bulk
            // (16 § SIMD), still broken at kMaxPartialLine.
            const auto stop = simd::find_non_text(raw.substr(i));
            auto run = stop == simd::kNpos ? raw.size() - i : stop;
            while (run > 0) {
                const auto take = std::min(run, kMaxPartialLine - line_.size());
                line_.append(raw.substr(i, take));
                i += take;
                run -= take;
                if (line_.size() >= kMaxPartialLine) {
                    spill_partial();
                }
            }
            if (i == raw.size()) {
                break;
            }
        }
        const char ch = raw[i++];
        const auto c = static_cast<unsigned char>(ch);
        switch (esc_) {
        case Esc::esc:
            // `ESC ( B` and its kin pick a character set: the byte after them is not text
            if (c == '[') {
                esc_ = Esc::csi;
            } else if (c == ']') {
                esc_ = Esc::osc;
            } else if (c == '(' || c == ')' || c == '*' || c == '+') {
                esc_ = Esc::charset;
            } else {
                esc_ = Esc::none;
            }
            continue;
        case Esc::charset:
            esc_ = Esc::none;
            continue;
        case Esc::csi:
            if (c >= 0x40 && c <= 0x7e) {
                esc_ = Esc::none;
            }
            continue;
        case Esc::osc:
            if (c == 0x07) {
                esc_ = Esc::none;
            } else if (c == 0x1b) {
                esc_ = Esc::osc_esc;
            }
            continue;
        case Esc::osc_esc:
            esc_ = c == '\\' ? Esc::none : Esc::osc;
            continue;
        case Esc::none:
            break;
        }
        if (c == 0x1b) {
            esc_ = Esc::esc;
            continue;
        }
        if (c == '\n') {
            pending_cr_ = false;
            end_line();
            continue;
        }
        if (c == '\r') {
            // A finished redraw (a progress bar): a changed one is progress to the silence
            // detector, the same one again is not.
            if (!pending_cr_ && !line_.empty() && novel(line_)) {
                saw_novel_ = true;
            }
            pending_cr_ = true;
            continue;
        }
        if (c == '\b') {
            // The cursor steps back one character; what is written next replaces the rest.
            auto at = std::min(back_to_, line_.size());
            if (at > 0) {
                --at;
                while (at > 0 && (static_cast<unsigned char>(line_[at]) & 0xC0U) == 0x80U) {
                    --at; // a continuation byte: the character starts before it
                }
            }
            back_to_ = at;
            continue;
        }
        if (c < 0x20 && c != '\t') {
            continue;
        }
        if (pending_cr_) {
            line_.clear(); // a redraw: only the final segment of the line survives
            pending_cr_ = false;
            back_to_ = std::string::npos;
        }
        if (back_to_ != std::string::npos) {
            line_.resize(back_to_);
            back_to_ = std::string::npos;
        }
        line_.push_back(ch);
        if (line_.size() >= kMaxPartialLine) {
            spill_partial();
        }
    }
}

bool OutputCapture::novel(std::string_view line) {
    const auto h = hash_bytes(line);
    if (std::ranges::find(recent_, h) != recent_.end()) {
        return false;
    }
    recent_.push_back(h);
    if (recent_.size() > limits_.novelty_window) {
        recent_.pop_front();
    }
    return true;
}

// A newline-free stream: the piece goes to the spill as is, so the full log keeps the line whole.
void OutputCapture::spill_partial() {
    if (!spill_) {
        cut_line_ = true;
        overflow_to_disk();
    }
    write_spill(line_);
    if (!partial_) {
        partial_head_ = line_;
        partial_ = true;
    }
    line_piece(false);
    line_.clear();
    reach_ = 0;
    back_to_ = std::string::npos;
}

void OutputCapture::end_line() {
    ++line_count_;
    reach_ = 0;
    back_to_ = std::string::npos;
    if (partial_) {
        write_spill(line_);
        write_spill("\n");
        line_piece(true);
        seam_.clear();
        line_.clear();
        partial_ = false;
        auto head = std::exchange(partial_head_, {});
        if (novel(head)) {
            saw_novel_ = true;
        }
        last_line_.assign(head, 0, std::min(head.size(), kMaxLineInRam));
        push_line(std::move(head), false);
        return;
    }
    if (on_line_) {
        on_line_(line_, LineEdges{});
    }
    if (novel(line_)) {
        saw_novel_ = true;
    }
    last_line_.assign(line_, 0, std::min(line_.size(), kMaxLineInRam));
    push_line(std::exchange(line_, {}), true);
}

// One piece of a line too long to hold, to on_line: led by the seam of the piece before; `ends`
// for the last one.
void OutputCapture::line_piece(bool ends) {
    if (!on_line_) {
        return;
    }
    const bool starts = seam_.empty(); // the first piece: nothing of the line came before
    seam_ += line_;
    on_line_(seam_, LineEdges{.starts = starts, .ends = ends});
    seam_.erase(0, seam_.size() - std::min(seam_.size(), kSeam));
}

void OutputCapture::push_line(std::string line, bool to_spill) {
    if (spill_ && to_spill) {
        write_spill(line);
        write_spill("\n");
    }
    if (to_spill && line.size() > kMaxLineInRam && !spill_) {
        cut_line_ = true;
        overflow_to_disk();
        write_spill(line);
        write_spill("\n");
    }
    line = cut_line(std::move(line));
    if (!head_full_) {
        if (head_size_ + line.size() + 1 <= limits_.head_bytes) {
            head_size_ += line.size() + 1;
            head_.push_back(std::move(line));
            return;
        }
        head_full_ = true;
    }
    tail_size_ += line.size() + 1;
    tail_.push_back(std::move(line));
    while (tail_.size() > limits_.tail_lines || tail_size_ > limits_.tail_bytes) {
        if (!spill_) {
            overflow_to_disk();
        }
        if (elided_lines_ == 0) {
            first_elided_line_ = head_.size() + 1;
        }
        tail_size_ -= tail_.front().size() + 1;
        tail_.pop_front();
        ++elided_lines_;
    }
}

void OutputCapture::overflow_to_disk() {
    if (spill_ || !spill_error_.empty()) {
        return;
    }
    std::error_code ec;
    std::filesystem::create_directories(spill_path_.parent_path(), ec);
    if (ec) {
        spill_error_ = std::format("{}: {}", spill_path_.parent_path().string(), ec.message());
        return;
    }
    // O_CLOEXEC: children never inherit the log fd. O_NOFOLLOW | O_NONBLOCK and a regular-file
    // check: a symlink or a FIFO planted at the path is reported, never followed or waited on.
    constexpr int kFlags = O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    if (limits_.fresh_log) {
        // Two runs never share a log: an id used again (a resumed session) gets the next number.
        const auto first = spill_path_;
        for (int n = 2; n <= kMaxLogSuffix; ++n) {
            spill_ = UniqueFd(::open(spill_path_.c_str(), kFlags | O_EXCL, 0600));
            if (spill_ || errno != EEXIST) {
                break;
            }
            spill_path_ =
                first.parent_path() /
                std::format("{}.{}{}", first.stem().string(), n, first.extension().string());
        }
    } else {
        spill_ = UniqueFd(::open(spill_path_.c_str(), kFlags, 0600));
    }
    if (!spill_) {
        spill_error_ =
            std::format("{}: {}", spill_path_.string(), std::generic_category().message(errno));
        return;
    }
    struct stat st{};
    if (::fstat(spill_.get(), &st) != 0 || !S_ISREG(st.st_mode)) {
        spill_error_ = std::format("{}: not a regular file", spill_path_.string());
        spill_.reset();
        return;
    }
    if ((st.st_mode & 077) != 0 && st.st_uid != ::geteuid()) {
        spill_error_ =
            std::format("{}: another user's file, and open to others", spill_path_.string());
        spill_.reset();
        return;
    }
    // Whatever the umask, and for a log an older lol left open. Best effort: a file system without
    // modes still gets the log.
    static_cast<void>(::fchmod(spill_.get(), 0600));
    for (const auto& l : head_) {
        write_spill(l);
        write_spill("\n");
    }
    for (const auto& l : tail_) {
        write_spill(l);
        write_spill("\n");
    }
}

void OutputCapture::flush_spill() {
    std::string_view rest = spill_buf_;
    while (spill_ && !rest.empty()) {
        const auto n = ::write(spill_.get(), rest.data(), rest.size());
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            spill_error_ =
                std::format("{}: {}", spill_path_.string(), std::generic_category().message(errno));
            spill_.reset();
            break;
        }
        rest.remove_prefix(static_cast<std::size_t>(n));
    }
    spill_buf_.clear();
}

void OutputCapture::write_spill(std::string_view text) {
    if (!spill_) {
        return;
    }
    spill_buf_ += text;
    if (spill_buf_.size() >= kSpillBuffer) {
        flush_spill();
    }
}

std::string OutputCapture::render() const {
    if (binary_) {
        return std::format("[binary output, {} bytes]", raw_bytes_);
    }
    std::string out;
    out.reserve(head_size_ + tail_size_ + 256);
    for (const auto& l : head_) {
        out += l;
        out += '\n';
    }
    if (elided_lines_ > 0) {
        out += std::format("… {} lines elided; read {} offset={}\n",
                           elided_lines_,
                           spill_path_.string(),
                           first_elided_line_);
    }
    for (const auto& l : tail_) {
        out += l;
        out += '\n';
    }
    if (!line_.empty()) {
        out += line_;
        out += '\n';
    }
    if (truncated()) {
        out += log_note();
        out += '\n';
    }
    if (!out.empty() && out.back() == '\n') {
        out.pop_back();
    }
    return out;
}

std::string OutputCapture::log_note() const {
    if (binary_) {
        return "no log: the output is binary";
    }
    if (!spill_error_.empty()) {
        return std::format("full output not saved: {}", spill_error_);
    }
    return std::format("full output: {}", spill_path_.string());
}

std::string OutputCapture::tail_text(std::size_t max_lines, std::size_t max_bytes) const {
    if (binary_) {
        return render();
    }
    std::vector<std::string_view> picked;
    std::size_t bytes = 0;
    auto take = [&](std::string_view l) {
        if (picked.size() >= max_lines || bytes + l.size() + 1 > max_bytes) {
            return false;
        }
        bytes += l.size() + 1;
        picked.push_back(l);
        return true;
    };
    if (!line_.empty() && !take(line_)) {
        return {};
    }
    bool more = true;
    for (auto it = tail_.rbegin(); more && it != tail_.rend(); ++it) {
        more = take(*it);
    }
    for (auto it = head_.rbegin(); more && it != head_.rend(); ++it) {
        more = take(*it);
    }
    std::string out;
    for (auto it = picked.rbegin(); it != picked.rend(); ++it) {
        out += *it;
        out += '\n';
    }
    if (!out.empty()) {
        out.pop_back();
    }
    return out;
}

} // namespace lol::tools
