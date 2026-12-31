#include "lol/tools/output.hpp"

#include "lol/config/scrub.hpp"
#include "lol/simd/simd.hpp"
#include "lol/tools/state.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <system_error>
#include <utility>

namespace lol::tools {

namespace {

constexpr std::size_t kSniffBytes = 8UZ * 1024;      // git's buffer_is_binary window
constexpr std::size_t kMaxLineInRam = 4UZ * 1024;    // longer lines are cut in RAM, whole on disk
constexpr std::size_t kLineEnd = 1UZ * 1024;         // of which this much is the line's end
constexpr std::size_t kMaxPartialLine = 64UZ * 1024; // what a newline-free stream is broken at
constexpr std::size_t kSpillBuffer = 64UZ * 1024;    // pending log bytes before a write(2)
constexpr int kMaxLogSuffix = 1000;                  // fresh_log: `<stem>.2.log` … then an error
constexpr std::size_t kSlack = 64UZ * 1024;          // let go of in one go, not line by line
constexpr std::size_t kFailures = 20;                // lines of a gap shown, and kept of each kind
constexpr std::size_t kFailureBytes = 160;           // of each

constexpr std::string_view kLineCut = " …[line cut]… ";

// Every word of a failure starts with one of these pairs of letters.
const simd::MultiLiteral& failure_starts() {
    static const simd::MultiLiteral kStarts(std::vector<std::string>{
        "er", "Er", "ER", "fa", "Fa", "FA", "pa", "Pa", "PA", "as", "As", "AS", "un", "\xE2\x9C"});
    return kStarts;
}

bool is(std::string_view text, std::size_t at, int (*kind)(int)) {
    return at < text.size() && kind(static_cast<unsigned char>(text[at])) != 0;
}

// `word`, in lower case, stands at `at` in any case.
bool stands_at(std::string_view line, std::size_t at, std::string_view word) {
    const auto text = line.substr(at, word.size());
    return std::ranges::equal(text, word, [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == b;
    });
}

// `no errors`, `0 failed`, `failures: 0`: `from` and `to` are the word's ends.
bool counts_none(std::string_view line, std::size_t from, std::size_t to) {
    const auto before = line.substr(0, from);
    if (before.ends_with("no ") || before.ends_with("without ") ||
        (before.ends_with("expected ") && !before.ends_with("unexpected ")) ||
        (before.ends_with("0 ") &&
         (before.size() == 2 || !is(before, before.size() - 3, std::isdigit)))) {
        return true;
    }
    auto after = line.substr(to);
    if (!after.starts_with(':') && !after.starts_with('=')) {
        return false;
    }
    after.remove_prefix(after.starts_with(": ") ? 2 : 1);
    return after.starts_with('0') && !is(after, 1, std::isdigit);
}

// Whether a word of a failure starts at `at`, one of failure_starts().
bool failure_at(std::string_view line, std::size_t at) {
    constexpr std::array<std::string_view, 4> kMarks{"✕", "✖", "✗", "✘"};
    const auto rest = line.substr(at);
    if (rest.starts_with('\xE2')) {
        return std::ranges::any_of(kMarks, [rest](auto mark) { return rest.starts_with(mark); });
    }
    if (rest.starts_with("ERR!") || rest.starts_with("undefined reference")) {
        return true; // npm's, the linker's
    }
    // Part of a name (`strerror`, `on-error`, `src/error`) is no word, `TypeError` is.
    const bool camel = is(line, at, std::isupper) && is(line, at + 1, std::islower);
    if (at > 0 && (std::string_view("_-/.\\").contains(line[at - 1]) ||
                   (!camel && is(line, at - 1, std::isalnum)))) {
        return false;
    }
    if (rest.starts_with("FAIL") && !is(rest, 4, std::isalnum) &&
        !rest.substr(4).starts_with('_')) {
        return true; // Go's and Jest's
    }

    struct Word {
        std::string_view text;
        bool stem; // `assertion`, `panicked`
    };

    constexpr std::array<Word, 6> kWords{{{"error", false},
                                          {"failed", false},
                                          {"failure", false},
                                          {"fatal", true},
                                          {"panic", true},
                                          {"assert", true}}};
    const auto word =
        std::ranges::find_if(kWords, [&](const Word& w) { return stands_at(line, at, w.text); });
    if (word == kWords.end()) {
        return false;
    }
    auto end = at + word->text.size();
    while (word->stem && is(line, end, std::isalpha)) {
        ++end;
    }
    end += end < line.size() && (line[end] == 's' || line[end] == 'S') ? 1U : 0U;
    const auto next = line.substr(end);
    const bool name = is(next, 0, std::isalnum) || next.starts_with('_') || next.starts_with('-') ||
                      next.starts_with('/') || (next.starts_with('.') && is(next, 1, std::isalnum));
    return !name && !counts_none(line, at, end);
}

// The lines of a text as each may stand by itself.
class SingleLines {
public:
    SingleLines(std::string text, const config::Scrubber* known)
        : text_(std::move(text)), found_(config::secrets_in_lines(text_, known)) {}

    // Without its end where that may be a private key's. None: a line of a key that goes over
    // several, of which nobody would know it. A key within its line is known there.
    [[nodiscard]] std::optional<std::string> line(std::size_t from, std::size_t to) const {
        const std::string_view text = text_;
        const bool of_key = std::ranges::any_of(found_.spans, [&](const auto& span) {
            return !span.guess && span.begin < to && span.end > from &&
                   text.substr(span.from, span.end - span.from).contains('\n');
        });
        return of_key ? std::nullopt : std::optional(found_.marked(text, from, to, to));
    }

private:
    std::string text_;
    config::Scrubber::Found found_;
};

} // namespace

bool tells_failure(std::string_view line) {
    const auto& starts = failure_starts();
    for (auto at = starts.find(line); at != simd::kNpos; at = starts.find(line, at + 1)) {
        if (failure_at(line, at)) {
            return true;
        }
    }
    return false;
}

bool names_place(std::string_view line) {
    std::size_t start = 0; // of the word
    std::size_t dot = 0;   // the last one behind its first character; `start`: none
    for (std::size_t i = 0; i < line.size(); ++i) {
        if (std::string_view(" \t(\"'").contains(line[i])) {
            start = i + 1;
            dot = start;
        } else if (line[i] == '.' && i > start) {
            dot = i;
        } else if (line[i] == ':' && dot > start && dot + 1 < i && is(line, i + 1, std::isdigit)) {
            return true;
        }
    }
    return false;
}

void OutputCapture::Failures::look(std::string_view above,
                                   std::string_view held,
                                   std::size_t size,
                                   std::uint64_t first,
                                   const config::Scrubber* known) {
    const auto text = held.substr(0, size);
    std::optional<SingleLines> lines; // of all there is, once needed
    const auto& starts = failure_starts();
    std::size_t counted = 0; // `first` is the number of the line that starts here
    for (auto at = starts.find(text); at != simd::kNpos;) {
        if (placed.size() >= kFailures && others.size() >= kFailures) {
            return;
        }
        if (!failure_at(text, at)) {
            at = starts.find(text, at + 1);
            continue;
        }
        const auto nl = at == 0 ? std::string_view::npos : text.rfind('\n', at - 1);
        const auto from = nl == std::string_view::npos ? 0 : nl + 1;
        const auto line = text.substr(from, text.find('\n', at) - from);
        first += static_cast<std::uint64_t>(
            std::ranges::count(text.substr(counted, from - counted), '\n'));
        counted = from;
        auto& kind = names_place(line) ? placed : others;
        if (kind.size() < kFailures) {
            // The same words again (a retry, a test run's own summary) say nothing more.
            const auto fresh = [&](std::string_view all) {
                const auto shown = config::first_bytes(all, kFailureBytes, known);
                return !std::ranges::contains(kind, shown, &Failure::line);
            };
            if (fresh(line)) {
                if (!lines) {
                    lines.emplace(std::string(above).append(held), known);
                }
                const auto begin = above.size() + from;
                if (const auto one = lines->line(begin, begin + line.size()); one && fresh(*one)) {
                    kind.push_back(
                        {.number = first,
                         .line = std::string(config::first_bytes(*one, kFailureBytes, known))});
                }
            }
        }
        at = starts.find(text, std::min(from + line.size(), text.size()));
    }
}

std::string OutputCapture::Failures::text(std::size_t max_lines) const {
    auto all = placed;
    all.resize(std::min(all.size(), max_lines));
    all.insert(all.end(),
               others.begin(),
               others.begin() +
                   static_cast<std::ptrdiff_t>(std::min(others.size(), max_lines - all.size())));
    std::ranges::sort(all, {}, &Failure::number);
    std::string out;
    for (const auto& f : all) {
        out += std::format("  {}: {}\n", f.number, f.line);
    }
    return out;
}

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
        const auto window =
            raw.substr(0, std::min<std::uint64_t>(raw.size(), kSniffBytes - raw_bytes_));
        if (window.find('\0') != std::string_view::npos) {
            binary_ = true;
            raw_bytes_ += raw.size();
            head_.clear();
            tail_.clear();
            line_.clear();
            gone_ = {};
            return true; // the first binary bytes are output too
        }
    }
    raw_bytes_ += raw.size();
    sanitize(raw);
    trim_tail();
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
    pending_cr_ = false;
    if (!binary_ && (!line_.empty() || partial_)) {
        end_line();
        trim_tail();
    }
    finished_ = true;
    flush_spill();
}

void OutputCapture::start_spill() {
    if (logs_ || binary_) {
        return; // already logging (everything is in it), or binary (nothing to log)
    }
    // Opening the log writes every line held so far; a failure is kept in spill_error_ and
    // reported by render().
    overflow_to_disk();
    flush_spill();
}

std::size_t OutputCapture::longest_line() const {
    return std::max(kMaxPartialLine, 2 * (config::longest_secret(known()) + kMaxLineInRam));
}

void OutputCapture::sanitize(std::string_view raw) {
    const auto most = longest_line();
    std::size_t i = 0;
    while (i < raw.size()) {
        if (esc_ == Esc::none && !pending_cr_ && back_to_ == std::string::npos) {
            // Printable ASCII up to the next control, escape or non-ASCII byte: appended in bulk
            // (16 § SIMD), still broken where a line is too long.
            const auto stop = simd::find_non_text(raw.substr(i));
            auto run = stop == simd::kNpos ? raw.size() - i : stop;
            while (run > 0) {
                const auto take = std::min(run, most - std::min(most, line_.size()));
                line_.append(raw.substr(i, take));
                i += take;
                run -= take;
                if (line_.size() >= most) {
                    spill_partial();
                }
            }
            if (i == raw.size()) {
                break;
            }
        }
        const char ch = raw[i++];
        const auto c = static_cast<unsigned char>(ch);
        if (esc_ != Esc::none && in_escape(c)) {
            continue;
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
        if ((c < 0x20 && c != '\t') || c == 0x7f) {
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
        if (line_.size() >= most) {
            spill_partial();
        }
    }
}

// One byte after an ESC, as a terminal takes it (ECMA-48); false: it is no part of the sequence,
// which was cut short there. A line break always ends one: a program killed in the middle of a
// title (`ESC ] 0;…` with no end) must not hide every line that follows.
bool OutputCapture::in_escape(unsigned char c) {
    const bool cut_short = c == '\n' || c == '\r' || c == 0x18 || c == 0x1a;
    switch (esc_) {
    case Esc::string: // a title, a link, a picture: up to BEL or `ESC \`
        if (c == 0x07) {
            esc_ = Esc::none;
        } else if (c == 0x1b) {
            esc_ = Esc::string_esc;
        } else if (cut_short) {
            esc_ = Esc::none;
            return false;
        }
        return true;
    case Esc::string_esc:
        if (c == '\\') {
            esc_ = Esc::none;
            return true;
        }
        esc_ = Esc::esc; // another sequence starts, and the string is over
        return in_escape(c);
    case Esc::csi:
        if (c >= 0x40 && c <= 0x7e) {
            esc_ = Esc::none;
            return true;
        }
        if (c >= 0x20 && c < 0x40) {
            return true;
        }
        break;
    case Esc::esc:
        if (c == '[') {
            esc_ = Esc::csi;
            return true;
        }
        if (c == ']' || c == 'P' || c == '_' || c == '^' || c == 'X') {
            esc_ = Esc::string;
            return true;
        }
        if (c >= 0x20 && c < 0x30) {
            return true; // `ESC ( B`: what picks a character set, then the byte that names it
        }
        if (c >= 0x30 && c <= 0x7e) {
            esc_ = Esc::none;
            return true;
        }
        break;
    case Esc::none:
        break;
    }
    esc_ = Esc::none;
    return false;
}

bool OutputCapture::novel(std::string_view line) {
    const auto h = hash_bytes(line);
    const auto bucket = [this](std::uint64_t hash) -> std::uint16_t& {
        return buckets_.at(hash % buckets_.size());
    };
    // Most new lines share their bucket with none: only the others are looked for.
    const auto held = std::min<std::uint64_t>(new_lines_, kNovelty);
    if (bucket(h) > 0 && std::ranges::contains(std::span(recent_).first(held), h)) {
        return false;
    }
    auto& oldest = recent_.at(new_lines_++ % kNovelty);
    if (held == kNovelty) {
        --bucket(oldest);
    }
    oldest = h;
    ++bucket(h);
    return true;
}

// A newline-free stream: the piece goes to the spill as is, so the full log keeps the line whole.
void OutputCapture::spill_partial() {
    cut_line_ = true;
    overflow_to_disk();
    write_spill(line_);
    if (!partial_) {
        partial_head_ = line_start();
        partial_ = true;
    }
    keep_partial_end();
    line_.clear();
    reach_ = 0;
    back_to_ = std::string::npos;
}

std::optional<std::string> OutputCapture::above_line() const {
    const auto last = [](std::string_view text, std::size_t bytes) {
        return text.substr(text.size() - std::min(text.size(), bytes));
    };
    const auto most = config::longest_secret(known());
    const auto of_tail = last(tail_, most);
    const auto above = last(above_tail(), most - of_tail.size());
    const auto open = partial_end_ + line_; // as one: a header may lie over both
    std::size_t reach = 0;
    for (const std::string_view text : {above, of_tail, std::string_view(open)}) {
        reach = std::max(reach, config::reach_over_lines(text, known()));
    }
    if (reach == 0) {
        return std::nullopt;
    }
    return std::string(last(std::string(above).append(of_tail), reach));
}

std::string OutputCapture::line_start() const {
    constexpr auto kStart = kMaxLineInRam - kLineEnd;
    const auto above = above_line();
    if (!above) {
        return std::string(config::first_bytes(line_, kStart, known()));
    }
    const auto text = *above + line_;
    const auto at = above->size() + kStart;
    auto cut = config::first_bytes(text, at, known()).size();
    if (cut < above->size()) { // of a key whose first lines are held: all of it
        cut = text.size() - config::last_bytes(text, text.size() - at, known()).size();
    }
    return text.substr(above->size(), cut - above->size());
}

bool OutputCapture::in_key() const {
    const auto above = above_line();
    if (!above) {
        return false;
    }
    const auto cut_at = [this](std::string_view text, std::size_t at, bool more) {
        return config::first_bytes(text, at, known(), more).size();
    };
    const auto ended = *above + line_ + '\n';
    const auto open = std::string_view(ended).substr(0, ended.size() - 1);
    return cut_at(ended, above->size(), false) < above->size() ||
           cut_at(ended, ended.size(), true) < ended.size() ||
           // Half of a key's line, as nothing has come behind it yet. Only one from above: a prompt
           // may well end in the first letter of a key.
           cut_at(open, open.size(), true) < above->size();
}

std::string OutputCapture::shown_line() const {
    if (!partial_ && line_.size() <= kMaxLineInRam) {
        return line_;
    }
    const auto over = above_line();
    const auto above = partial_ ? std::string() : over.value_or("");
    const auto start = partial_ ? partial_head_ : line_start();
    const auto text = above + (partial_ ? partial_end_ : "") + line_;
    auto end = text.size() - config::last_bytes(text, kLineEnd, known()).size();
    if (over) { // from where one starts that may go on in the next line
        end = std::min(end, config::first_bytes(text, text.size(), known(), true).size());
    }
    if (!partial_ && end <= above.size() + start.size()) {
        return line_;
    }
    return start + std::string(kLineCut) + text.substr(end);
}

void OutputCapture::keep_partial_end() {
    // Of a line that is still being written, tail_text() shows more than its end.
    const auto kept = kMaxLineInRam + config::longest_secret(known());
    partial_end_ += std::string_view(line_).substr(line_.size() - std::min(line_.size(), kept));
    partial_end_.erase(0, partial_end_.size() - std::min(partial_end_.size(), kept));
}

void OutputCapture::end_line() {
    ++line_count_;
    reach_ = 0;
    back_to_ = std::string::npos;
    if (partial_) {
        write_spill(line_);
        write_spill("\n");
        const auto shown = shown_line();
        line_.clear();
        partial_end_.clear();
        partial_ = false;
        last_line_ = std::exchange(partial_head_, {});
        saw_novel_ = novel(shown) || saw_novel_;
        push_line(shown + "\n");
        return;
    }
    if (on_line_) {
        on_line_(line_);
    }
    // The line before once more: a loop that prints one line for ever is worth no look further.
    if (line_ != last_line_) {
        saw_novel_ = novel(line_) || saw_novel_;
        last_line_ = line_;
    }
    const bool cut = line_.size() > kMaxLineInRam;
    if (cut) {
        cut_line_ = true;
        overflow_to_disk();
    }
    const auto shown = cut ? shown_line() + "\n" : std::string();
    line_ += '\n';
    write_spill(line_);
    push_line(cut ? shown : line_);
    line_.clear();
}

// One more line, its newline with it, of what is shown; the log has it already, or gets it with the
// head and the tail.
void OutputCapture::push_line(std::string_view line) {
    if (!head_full_ && head_.size() + line.size() <= limits_.head_bytes) {
        head_ += line;
        ++head_lines_;
        return;
    }
    head_full_ = true;
    tail_ += line;
    ++tail_lines_;
    if (tail_.size() > limits_.tail_bytes + kSlack) {
        trim_tail();
    }
}

std::string OutputCapture::held() const {
    return tail_ + shown_line();
}

std::string OutputCapture::below_head() const {
    return after_.size() < config::longest_secret(known()) ? after_ + held() : after_;
}

std::string OutputCapture::shown_head() const {
    if (elided_lines_ == 0) {
        return head_;
    }
    auto shown = config::first_lines(head_ + below_head(), head_.size(), known()).text;
    shown.resize(shown.rfind('\n') + 1); // whole lines; npos + 1: none
    return shown;
}

std::string OutputCapture::shown_tail() const {
    auto shown = held();
    return elided_lines_ == 0 ? shown
                              : config::last_lines(before_ + shown, shown.size(), known()).text;
}

// Lets go of the lines before the last tail_lines and tail_bytes, all of them in one go: what a
// command prints between two reads is passed over once, never line by line. The newest one stays,
// whatever its size.
void OutputCapture::trim_tail() {
    if (tail_.size() <= limits_.tail_bytes && tail_lines_ <= limits_.tail_lines) {
        return;
    }
    const std::string_view text = tail_;
    const auto last = text.size() < 2 ? std::string_view::npos : text.rfind('\n', text.size() - 2);
    auto from = last == std::string_view::npos ? 0 : last + 1; // the newest line's start
    std::uint64_t lines = 1;                                   // that stay
    for (; from > 0 && lines < limits_.tail_lines; ++lines) {
        const auto nl = from < 2 ? std::string_view::npos : text.rfind('\n', from - 2);
        const auto start = nl == std::string_view::npos ? 0 : nl + 1;
        if (text.size() - start > limits_.tail_bytes) {
            break;
        }
        from = start;
    }
    if (from == 0) {
        return;
    }
    overflow_to_disk();
    const auto reach = config::longest_secret(known());
    after_ += text.substr(0, std::min(from, reach - std::min(after_.size(), reach)));
    if (elided_lines_ == 0) {
        before_ = head_;
        looked_ = head_.size();
        looked_lines_ = head_lines_;
    }
    before_.append(text, 0, from);
    elided_lines_ += std::exchange(tail_lines_, lines) - lines;
    tail_.erase(0, from);
    if (before_.size() > looked_ + 2 * reach) { // not at every read
        // A key that a line belongs to may go on for so long behind it.
        const auto until = before_.rfind('\n', before_.size() - reach) + 1; // npos + 1: 0
        look_on(gone_, before_, until);
        looked_lines_ += static_cast<std::uint64_t>(
            std::ranges::count(std::string_view(before_).substr(looked_, until - looked_), '\n'));
        before_.erase(0, until - std::min(until, reach));
        looked_ = std::min(until, reach);
    }
}

void OutputCapture::look_on(Failures& all, std::string_view text, std::size_t until) const {
    all.look(
        text.substr(0, looked_), text.substr(looked_), until - looked_, looked_lines_ + 1, known());
}

void OutputCapture::overflow_to_disk() {
    if (logs_ || !spill_error_.empty()) {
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
    logs_ = true;
    write_spill(head_);
    write_spill(tail_);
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
    if (finished_) {
        spill_.reset(); // an ended task is kept for its text, not with a descriptor
    }
}

void OutputCapture::write_spill(std::string_view text) {
    if (!spill_ || logged_ >= limits_.log_bytes) {
        return;
    }
    logged_ += text.size();
    spill_buf_ += text;
    if (spill_buf_.size() >= kSpillBuffer) {
        flush_spill();
    }
}

std::string OutputCapture::render(bool failed) const {
    if (binary_) {
        return std::format("[binary output, {} bytes]", raw_bytes_);
    }
    std::string out;
    out.reserve(head_.size() + tail_.size() + 4096);
    const auto head = shown_head();
    const auto tail = shown_tail();
    out += head;
    if (elided_lines_ > 0) {
        std::string why;
        if (failed) {
            auto all = gone_;
            look_on(all, before_ + held(), before_.size());
            why = all.text(kFailures);
        }
        const auto lines = [](std::string_view text) {
            return static_cast<std::uint64_t>(std::ranges::count(text, '\n'));
        };
        const auto of_head = lines(head_) - lines(head);
        const auto of_tail = lines(tail_) - lines(tail);
        out += std::format("… {} lines elided (from line {} of the log){}\n{}",
                           of_head + elided_lines_ + of_tail,
                           head_lines_ - of_head + 1,
                           why.empty() ? "" : "; of them:",
                           why.empty() ? why : why + "…\n");
    }
    out += tail;
    if (!out.empty() && !out.ends_with('\n')) { // the unfinished line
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
    return logged_ < limits_.log_bytes
               ? std::format("full output: {}", spill_path_.string())
               : std::format("the output's first {} MB: {}", logged_ >> 20U, spill_path_.string());
}

std::string OutputCapture::tail_text(std::size_t max_lines, std::size_t max_bytes) const {
    if (binary_) {
        return render();
    }
    // No further back than there is a key's length in front of, whatever was let go of.
    max_bytes = std::min(max_bytes, kMaxLineInRam);
    // The unfinished line, or its end: what of it went to the log is no longer in line_.
    const auto open = partial_ ? partial_end_ + line_ : line_;
    const auto text = std::format("{}{}{}{}", above_tail(), tail_, open, open.empty() ? "" : "\n");
    auto from = text.size();
    for (std::size_t lines = 0; from > 0 && lines < max_lines; ++lines) {
        const auto nl = from < 2 ? std::string::npos : text.rfind('\n', from - 2);
        const auto start = nl == std::string::npos ? 0 : nl + 1;
        if (text.size() - start > max_bytes) {
            // The newest line may be over the budget by itself: its end is shown, never nothing.
            from = lines == 0 ? text.size() - 1 - max_bytes : from;
            break;
        }
        from = start;
    }
    // A key may start in a line above any of these.
    auto end = config::last_lines(text, text.size() - from, known()).text;
    if (end.empty()) {
        return std::string(from < text.size() ? config::kRedacted : "");
    }
    end.resize(end.size() - (end.ends_with('\n') ? 1 : 0));
    return end;
}

std::string OutputCapture::failures_before(std::size_t shown, std::size_t max_lines) const {
    if (binary_) {
        return {};
    }
    // The lines held, less the last `shown`: the tail's own, then the head's.
    const auto less_last = [&shown](std::string_view text) {
        for (; shown > 0 && !text.empty(); --shown) {
            const auto nl =
                text.size() < 2 ? std::string_view::npos : text.rfind('\n', text.size() - 2);
            text = text.substr(0, nl == std::string_view::npos ? 0 : nl + 1);
        }
        return text;
    };
    shown -= (partial_ || !line_.empty()) && shown > 0 ? 1U : 0U; // tail_text() shows that one too
    const auto last = line_count_ - std::min<std::uint64_t>(line_count_, shown);
    const auto tail = less_last(tail_).size();
    const auto head = elided_lines_ > 0 ? head_.size() : less_last(head_).size();
    Failures all;
    all.look("", head_ + below_head(), head, 1, known());
    for (const auto& [from, to] :
         {std::pair{&gone_.placed, &all.placed}, std::pair{&gone_.others, &all.others}}) {
        std::ranges::copy_if(*from, std::back_inserter(*to), [to](const Failure& f) {
            return !std::ranges::contains(*to, f.line, &Failure::line);
        });
    }
    if (elided_lines_ == 0) {
        all.look(head_, held(), tail, head_lines_ + 1, known());
    } else {
        look_on(all, before_ + held(), before_.size() + tail);
    }
    for (auto* const kind : {&all.placed, &all.others}) { // the last ones may be let go of already
        std::erase_if(*kind, [last](const Failure& f) { return f.number > last; });
    }
    return all.text(max_lines);
}

} // namespace lol::tools
