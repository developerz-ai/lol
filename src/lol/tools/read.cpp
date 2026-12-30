// read (contracts § 3): `N: text` lines, paged by offset/limit and by what is left of the step's
// output budget. A file up to 1 MiB is loaded; a bigger one is paged through a mapped view and its
// cached line index, never copied whole. Images → an Image part; PDFs → text via pdftotext;
// directories → a capped listing; `diff` → a range's files by churn, or one file's hunks; a missing
// path → the nearest one that does. Records what it showed for the stale-read guard.

#include "lol/config/scrub.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/executor.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/near.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/walk.hpp"
#include "lol/tools/workers.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::tools {

namespace {

using std::chrono::milliseconds;

constexpr std::int64_t kDefaultLimit = 2000;
constexpr std::size_t kMaxLineChars = 2000;
// A page leaves this much of the result cap for the continuation note and reminders.
constexpr std::size_t kPageReserve = 2UZ * 1024;
// Less than this left of the step: say so instead of showing a sliver of a page.
constexpr std::size_t kMinPage = 4UZ * 1024;
constexpr std::size_t kMaxDiffList = 64UZ * 1024 * 1024;
constexpr milliseconds kGitDeadline{120'000};
constexpr std::size_t kMaxListing = 200;
constexpr std::size_t kMaxImageBytes = 5UZ * 1024 * 1024;
constexpr std::size_t kMaxPdfText = 4UZ * 1024 * 1024;
constexpr milliseconds kPdfDeadline{60'000};

std::string base64(std::string_view in) {
    static constexpr std::string_view kAlphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((in.size() + 2) / 3 * 4);
    std::size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        const auto n = (static_cast<std::uint32_t>(static_cast<unsigned char>(in[i])) << 16U) |
                       (static_cast<std::uint32_t>(static_cast<unsigned char>(in[i + 1])) << 8U) |
                       static_cast<std::uint32_t>(static_cast<unsigned char>(in[i + 2]));
        out += kAlphabet[(n >> 18U) & 63U];
        out += kAlphabet[(n >> 12U) & 63U];
        out += kAlphabet[(n >> 6U) & 63U];
        out += kAlphabet[n & 63U];
    }
    if (i < in.size()) {
        auto n = static_cast<std::uint32_t>(static_cast<unsigned char>(in[i])) << 16U;
        if (i + 1 < in.size()) {
            n |= static_cast<std::uint32_t>(static_cast<unsigned char>(in[i + 1])) << 8U;
        }
        out += kAlphabet[(n >> 18U) & 63U];
        out += kAlphabet[(n >> 12U) & 63U];
        out += i + 1 < in.size() ? kAlphabet[(n >> 6U) & 63U] : '=';
        out += '=';
    }
    return out;
}

// A picture the model cannot take as is, and the command that turns it into a PNG it can.
std::optional<std::string_view> unsent_picture(std::string_view bytes) {
    if (bytes.starts_with("BM") && bytes.size() >= 26) {
        return "a BMP";
    }
    if (bytes.starts_with("II*\0") || bytes.starts_with("MM\0*")) {
        return "a TIFF";
    }
    if (bytes.size() >= 12 && bytes.substr(4, 8) == "ftypheic") {
        return "a HEIC";
    }
    return std::nullopt;
}

// Why a binary file is not shown, with the way to see it when there is one.
std::string not_text(const std::filesystem::path& path, std::string_view head, std::uint64_t size) {
    if (const auto kind = unsent_picture(head)) {
        return std::format("{} is {} picture ({} bytes), a format models do not take; convert it, "
                           "then read the PNG: `magick {} {}.png`",
                           path.string(),
                           *kind,
                           size,
                           path.string(),
                           (path.parent_path() / path.stem()).string());
    }
    if (head.starts_with("\xFF\xFE") || head.starts_with("\xFE\xFF")) {
        return std::format("{} is UTF-16 text ({} bytes); not shown, `iconv -f UTF-16 -t UTF-8 {}` "
                           "prints it",
                           path.string(),
                           size,
                           path.string());
    }
    return std::format("{} is a binary file ({} bytes); not shown", path.string(), size);
}

std::string_view image_type(std::string_view bytes) {
    if (bytes.starts_with("\x89PNG\r\n\x1a\n")) {
        return "image/png";
    }
    if (bytes.starts_with("\xFF\xD8\xFF")) {
        return "image/jpeg";
    }
    if (bytes.starts_with("GIF87a") || bytes.starts_with("GIF89a")) {
        return "image/gif";
    }
    if (bytes.size() >= 12 && bytes.starts_with("RIFF") && bytes.substr(8, 4) == "WEBP") {
        return "image/webp";
    }
    return {};
}

struct Pixels {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

std::uint32_t big_endian(std::string_view b, std::size_t at, std::size_t n) {
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < n; ++i) {
        v = (v << 8U) | static_cast<unsigned char>(b[at + i]);
    }
    return v;
}

std::uint32_t little_endian(std::string_view b, std::size_t at, std::size_t n) {
    std::uint32_t v = 0;
    for (std::size_t i = n; i > 0; --i) {
        v = (v << 8U) | static_cast<unsigned char>(b[at + i - 1]);
    }
    return v;
}

// Width and height from the header of an image_type() file; nullopt when the header is cut or
// unknown (the picture then goes out as before: only a measured size is refused).
std::optional<Pixels> pixels_of(std::string_view type, std::string_view b) {
    if (type == "image/png" && b.size() >= 24) {
        return Pixels{.width = big_endian(b, 16, 4), .height = big_endian(b, 20, 4)};
    }
    if (type == "image/gif" && b.size() >= 10) {
        return Pixels{.width = little_endian(b, 6, 2), .height = little_endian(b, 8, 2)};
    }
    if (type == "image/webp" && b.size() >= 30) {
        const auto chunk = b.substr(12, 4);
        if (chunk == "VP8 ") {
            return Pixels{.width = little_endian(b, 26, 2) & 0x3FFFU,
                          .height = little_endian(b, 28, 2) & 0x3FFFU};
        }
        if (chunk == "VP8L") {
            const auto bits = little_endian(b, 21, 4);
            return Pixels{.width = (bits & 0x3FFFU) + 1, .height = ((bits >> 14U) & 0x3FFFU) + 1};
        }
        if (chunk == "VP8X") {
            return Pixels{.width = little_endian(b, 24, 3) + 1,
                          .height = little_endian(b, 27, 3) + 1};
        }
        return std::nullopt;
    }
    if (type == "image/jpeg") {
        // Segments from after SOI to the first frame header (SOFn, not DHT/JPG/DAC).
        std::size_t at = 2;
        while (at + 9 <= b.size() && static_cast<unsigned char>(b[at]) == 0xFFU) {
            const auto marker = static_cast<unsigned char>(b[at + 1]);
            if (marker == 0xFFU) {
                ++at; // fill byte
                continue;
            }
            if (marker >= 0xC0U && marker <= 0xCFU && marker != 0xC4U && marker != 0xC8U &&
                marker != 0xCCU) {
                return Pixels{.width = big_endian(b, at + 7, 2),
                              .height = big_endian(b, at + 5, 2)};
            }
            at += 2 + big_endian(b, at + 2, 2);
        }
    }
    return std::nullopt;
}

// The largest side a provider takes (Anthropic refuses the whole request past it).
constexpr std::uint32_t kMaxImageSide = 8000;

// An image as the model gets it: its size in the text, refused with the fix when a side is too
// long to be accepted.
ToolResult
image_result(const std::filesystem::path& path, std::string_view type, std::string_view bytes) {
    const auto px = pixels_of(type, bytes);
    if (px && std::max(px->width, px->height) > kMaxImageSide) {
        return fail(std::format(
            "{}: {} of {}×{} px; a model takes at most {} px a side, so it was not sent. Cut it "
            "into pieces and read those: `magick {} -crop {}x{} +repage {}-%d.png` (or shrink it: "
            "`-resize {}x{}`)",
            path.string(),
            type,
            px->width,
            px->height,
            kMaxImageSide,
            path.string(),
            std::min(px->width, kMaxImageSide),
            std::min(px->height, kMaxImageSide / 2),
            path.stem().string(),
            kMaxImageSide,
            kMaxImageSide));
    }
    ToolResult r =
        ok(px ? std::format("image {} ({}, {}×{} px, {} bytes)",
                            path.string(),
                            type,
                            px->width,
                            px->height,
                            bytes.size())
              : std::format("image {} ({}, {} bytes)", path.string(), type, bytes.size()));
    r.image = Image{.media_type = std::string(type), .base64 = base64(bytes)};
    return r;
}

// "did you mean" for a path that does not exist: the nearest existing path (near.hpp).
std::string missing(const std::filesystem::path& path, const std::filesystem::path& cwd) {
    if (const auto near = nearest_path(path, cwd)) {
        return std::format("{} does not exist; did you mean {}?", path.string(), near->string());
    }
    return std::format("{} does not exist", path.string());
}

ToolResult listing(const std::filesystem::path& dir) {
    std::error_code ec;
    std::vector<std::string> names;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        auto name = it->path().filename().string();
        std::error_code unknown;
        if (it->symlink_status(unknown).type() == std::filesystem::file_type::directory) {
            name += '/';
        }
        names.push_back(std::move(name));
    }
    if (ec) {
        return fail(std::format("{}: {}", dir.string(), ec.message()));
    }
    std::ranges::sort(names);
    std::string out = std::format("{}/ ({} entries)", dir.string(), names.size());
    std::string first_quoted;
    for (std::size_t i = 0; i < std::min(names.size(), kMaxListing); ++i) {
        auto shown = search::quoted_name(names[i]);
        if (first_quoted.empty() && shown.starts_with('"')) {
            first_quoted = shown;
        }
        out += "\n" + shown;
    }
    if (names.size() > kMaxListing) {
        out += std::format("\n… {} more; use glob to narrow", names.size() - kMaxListing);
    }
    if (!first_quoted.empty()) {
        out += "\n" + search::quoted_note(first_quoted);
    }
    return ok(std::move(out));
}

// What a page may show, and whose keys no cut line of it goes through.
struct Page {
    std::size_t bytes = 0;
    const config::Scrubber* known = nullptr;
};

Page less(Page page, std::size_t bytes) {
    page.bytes -= std::min(page.bytes, bytes);
    return page;
}

// One `N: text` line, appended to `out` only when the page has room for it (or it is the first).
// `head` is the start of a line of `full` bytes (CR already dropped), cut at kMaxLineChars on a
// character boundary.
bool append_line(std::string& out,
                 Page page,
                 bool first,
                 std::int64_t n,
                 std::string_view head,
                 std::size_t full) {
    const bool whole = full <= kMaxLineChars && head.size() >= full;
    const auto text =
        whole ? head.substr(0, full)
              : config::first_bytes(head, kMaxLineChars, page.known, /*more=*/head.size() < full);
    const auto number = std::to_string(n) + ": "; // so short that neither it nor "\n" allocates
    const auto end = whole ? std::string("\n")
                           : std::format(" … [line cut at {} of {} chars]\n", text.size(), full);
    if (!first && out.size() + number.size() + text.size() + end.size() > page.bytes) {
        return false;
    }
    out.append(number).append(text).append(end);
    return true;
}

// Takes the secrets out of a page that go over a line break. Each line gets its number in front, so
// such a secret is none any more to whoever scrubs the page later, and nothing tells that a page
// which starts or ends inside one has a part of it. A secret within its line stays: they know it.
class BrokenSecrets {
public:
    // `page` and `limit`: how much a page shows at most, in bytes and in lines.
    BrokenSecrets(const config::Scrubber* known, std::size_t page, std::int64_t limit)
        : known_(known)
        , reach_(config::longest_secret(known))
        , ahead_(std::cmp_less(limit, page / kMaxLineChars)
                     ? static_cast<std::size_t>(limit) * kMaxLineChars
                     : page) {}

    struct Part {
        std::uint64_t from;
        std::size_t bytes;
    };

    // What search() needs of the text (or as much of it as there is) before line() can tell what
    // to take out of the one at `at`: from a longest secret in front of it to one behind the page.
    [[nodiscard]] std::optional<Part> needs(std::uint64_t at, std::string_view head) const {
        if (at + std::min(head.size(), kHead) <= searched_) {
            return std::nullopt;
        }
        const std::size_t before = std::min<std::uint64_t>(at, reach_);
        return Part{.from = at - before, .bytes = before + std::max(ahead_, kHead) + reach_};
    }

    void search(Part part, std::string_view text) {
        searched_ = part.from + part.bytes - reach_;
        from_ = part.from;
        next_ = 0;
        spans_.clear();
        auto found = config::secrets_in(text, known_).spans;
        if (text.contains("\r\n")) { // a key may be configured with the line ends of another system
            add_without_returns(text, found);
        }
        std::size_t until = 0; // where the last of them ends
        for (const auto& span : found) {
            // One may start inside it: a key that ends in the name of a signed parameter.
            if (span.from < until ||
                text.substr(span.begin, span.end - span.begin).contains('\n')) {
                spans_.push_back(span);
                until = std::max(until, span.end);
            }
        }
    }

    struct Line {
        std::string text; // empty: as it is
        std::size_t full = 0;
    };

    // The start of the line at `at`, of `full` bytes, with a mark for each part of such a secret.
    [[nodiscard]] Line line(std::uint64_t at, std::string_view head, std::size_t full) {
        head = head.substr(0, std::min(full, kHead));
        Line out;
        std::size_t done = 0;
        while (next_ < spans_.size() && from_ + spans_[next_].end <= at) {
            ++next_;
        }
        for (const auto& span : std::span(spans_).subspan(next_)) {
            const std::size_t begin = std::max(from_ + span.begin, at) - at;
            const std::size_t end = std::clamp(from_ + span.end, at, at + head.size()) - at;
            if (begin >= head.size()) {
                break;
            }
            if (begin >= done && end > begin) { // else it goes on from the one before it
                out.text.append(head.substr(done, begin - done)).append(config::kRedacted);
            }
            done = std::max(done, end);
        }
        if (!out.text.empty()) {
            out.text.append(head.substr(done));
            out.full = full - head.size() + out.text.size();
        }
        return out;
    }

private:
    // More than a line shows, as its cut looks at what is behind it.
    static constexpr std::size_t kHead = kMaxLineChars + 4;

    // The secrets of `text` without the returns at the ends of its lines.
    void add_without_returns(std::string_view text, std::vector<config::Scrubber::Span>& found) {
        std::string plain;
        plain.reserve(text.size());
        std::vector<std::size_t> gone; // where the breaks are in `plain` that had one in front
        for (std::size_t at = 0; at < text.size();) {
            const auto end = std::min(text.find("\r\n", at), text.size());
            plain += text.substr(at, end - at);
            if (end < text.size()) {
                gone.push_back(plain.size());
            }
            at = end + 1; // behind the return
        }
        const auto there = [&gone](std::size_t at) {
            return at + static_cast<std::size_t>(std::ranges::upper_bound(gone, at) - gone.begin());
        };
        const auto in_plain = config::secrets_in(plain, known_).spans;
        for (const auto& span : in_plain) {
            found.push_back({.begin = there(span.begin),
                             .end = there(span.end - 1) + 1,
                             .from = there(span.from)});
        }
        std::ranges::sort(found, {}, &config::Scrubber::Span::begin);
    }

    const config::Scrubber* known_;
    std::size_t reach_;
    std::size_t ahead_;
    std::uint64_t searched_ = 0; // up to there line() can tell
    std::uint64_t from_ = 0;     // where the searched part starts
    std::vector<config::Scrubber::Span> spans_;
    std::size_t next_ = 0; // the first of them that may reach into the next line
};

class Pager {
public:
    // `call`: the arguments of the next call besides offset (`diff: "a..b", path: "x"`), named in
    // the continuation hint when the offset alone would not say what to read.
    Pager(std::int64_t offset, std::int64_t limit, Page page, std::string call = {})
        : offset_(offset)
        , limit_(limit)
        , page_(page)
        , call_(std::move(call))
        , secrets_(page.known, page.bytes, limit) {
        out_.reserve(page.bytes + kPageReserve); // one buffer per page, never regrown line by line
    }

    // false: the page is full and `n` is the first line left out.
    bool add(std::int64_t n, std::string_view head, std::size_t full) {
        if (shown_ >= limit_) {
            next_ = n;
            return false;
        }
        if (!append_line(out_, page_, shown_ == 0, n, head, full)) {
            next_ = n;
            return false;
        }
        ++shown_;
        return true;
    }

    // The line at `at` of a text, of which `take` gives a part: the secrets that go over a line
    // break are taken out of it. false as above.
    template <class Take>
    std::expected<bool, std::string>
    add(std::int64_t n, std::uint64_t at, std::string_view head, std::size_t full, Take&& take) {
        if (shown_ < limit_) {
            if (const auto part = secrets_.needs(at, head)) {
                const auto text = std::forward<Take>(take)(part->from, part->bytes);
                if (!text) {
                    return std::unexpected(text.error());
                }
                secrets_.search(*part, *text);
            }
            if (const auto line = secrets_.line(at, head, full); !line.text.empty()) {
                const bool added = add(n, line.text, line.full);
                whole_ = whole_ && !added;
                return added;
            }
        }
        return add(n, head, full);
    }

    // No secret was taken out of what it shows.
    [[nodiscard]] bool whole() const { return whole_; }

    // `total`: how many lines `of` has (for a list: its entries, named by `what`).
    [[nodiscard]] std::string finish(std::uint64_t total,
                                     std::string_view of = "the file",
                                     std::string_view what = "lines") && {
        if (shown_ == 0) {
            return total == 0
                       ? std::string("(empty file)")
                       : std::format(
                             "(offset {} is past the end: {} has {} {})", offset_, of, total, what);
        }
        if (!whole_) {
            out_ +=
                std::format("[{}: a key over several lines, which the file has as it is; change "
                            "the other lines with edit, a write is refused]\n",
                            config::kRedacted);
        }
        if (next_ != 0) {
            out_ += std::format("… more lines follow; continue with offset={}", next_);
            if (!call_.empty()) {
                out_ += std::format(": read {{{}, offset: {}}}", call_, next_);
            }
        } else {
            out_.pop_back();
        }
        return std::move(out_);
    }

private:
    std::int64_t offset_;
    std::int64_t limit_;
    Page page_;
    std::string call_;
    std::string out_;
    BrokenSecrets secrets_;
    std::int64_t shown_ = 0;
    std::int64_t next_ = 0; // first line not shown, 0 = all shown
    bool whole_ = true;
};

// What a page shows, and whether no secret was taken out of it.
struct PageText {
    std::string text;
    bool whole = true;
};

PageText finished(Pager&& pager, std::uint64_t total) {
    const bool whole = pager.whole();
    return {.text = std::move(pager).finish(total), .whole = whole};
}

std::string_view without_bom(std::string_view text) {
    if (text.starts_with("\xEF\xBB\xBF")) {
        text.remove_prefix(3); // shown without the BOM; edit/write keep it
    }
    return text;
}

// The line `offset` names in a text of `total` lines: -20 is the first of the last 20.
std::int64_t first_line_of(std::int64_t offset, std::uint64_t total) {
    return std::max<std::int64_t>(
        offset < 0 ? static_cast<std::int64_t>(total) + offset + 1 : offset, 1);
}

// `N: text` for lines [offset, offset+limit) of text in memory.
PageText numbered(std::string_view text, std::int64_t offset, std::int64_t limit, Page page) {
    text = without_bom(text);
    if (offset < 0) {
        const auto breaks = static_cast<std::uint64_t>(std::ranges::count(text, '\n'));
        offset = first_line_of(offset, breaks + (text.empty() || text.ends_with('\n') ? 0 : 1));
    }
    Pager pager(offset, limit, page);
    const auto take = [text](std::uint64_t from,
                             std::size_t n) -> std::expected<std::string_view, std::string> {
        return text.substr(from, n);
    };
    std::uint64_t line = 0;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto nl = text.find('\n', pos);
        const auto end = nl == std::string_view::npos ? text.size() : nl;
        ++line;
        if (static_cast<std::int64_t>(line) >= offset) {
            auto content = text.substr(pos, end - pos);
            if (content.ends_with('\r')) {
                content.remove_suffix(1);
            }
            const auto number = static_cast<std::int64_t>(line);
            if (!pager.add(number, pos, content, content.size(), take).value_or(false)) {
                break;
            }
        }
        pos = end + 1;
    }
    return finished(std::move(pager), line);
}

// The same over a mapped file: a jump to the line's checkpoint in its index, then at most
// LineIndex::kStride lines scanned to reach it, and only the shown lines' heads copied, and once
// what BrokenSecrets needs around them.
std::expected<PageText, std::string> numbered(const MappedFile& file,
                                              const LineIndex& index,
                                              std::int64_t offset,
                                              std::int64_t limit,
                                              Page page,
                                              std::string call = {}) {
    offset = first_line_of(offset, index.lines);
    Pager pager(offset, limit, page, std::move(call));
    const auto want = static_cast<std::uint64_t>(offset);
    if (want > index.lines) {
        return finished(std::move(pager), index.lines);
    }
    const auto take = [&file](std::uint64_t from, std::size_t n) { return file.copy(from, n); };
    const auto k =
        std::min<std::uint64_t>((want - 1) / LineIndex::kStride, index.starts.size() - 1);
    std::uint64_t pos = index.starts[k];
    std::uint64_t line = k * LineIndex::kStride + 1;
    const auto end_of = [&](std::uint64_t from) -> std::expected<std::uint64_t, std::string> {
        auto nl = file.find("\n", from);
        if (!nl) {
            return std::unexpected(nl.error());
        }
        return *nl == MappedFile::npos ? file.size() : *nl;
    };
    for (; line < want; ++line) {
        auto end = end_of(pos);
        if (!end) {
            return std::unexpected(end.error());
        }
        pos = *end + 1;
    }
    // Each line's head lands here: a page copies no line onto the heap.
    std::array<char, kMaxLineChars + 4> line_buf{};
    for (; line <= index.lines; ++line) {
        auto end = end_of(pos);
        if (!end) {
            return std::unexpected(end.error());
        }
        std::size_t full = *end - pos;
        auto head = file.copy_into(pos, line_buf);
        if (!head) {
            return std::unexpected(head.error());
        }
        std::string_view text(line_buf.data(), std::min<std::size_t>(*head, full));
        auto start = pos;
        if (line == 1 && text.starts_with("\xEF\xBB\xBF")) {
            text.remove_prefix(3);
            full -= 3;
            start += 3;
        }
        if (full > 0) {
            // The line's last byte: in the head when the line is short, else one more byte.
            bool cr = false;
            if (full <= text.size()) {
                cr = text.substr(0, full).ends_with('\r');
            } else {
                std::array<char, 1> last{};
                if (auto got = file.copy_into(*end - 1, last); !got) {
                    return std::unexpected(got.error());
                }
                cr = last[0] == '\r';
            }
            if (cr) {
                --full;
            }
        }
        const auto added = pager.add(static_cast<std::int64_t>(line), start, text, full, take);
        if (!added) {
            return std::unexpected(added.error());
        }
        if (!*added) {
            break;
        }
        pos = *end + 1;
    }
    return finished(std::move(pager), index.lines);
}

// How many bytes this read may show: the result cap for the model's window, less what other calls
// of this step already took.
Page page_of(const Ctx& ctx) {
    Page page{.bytes = result_cap_bytes(ctx.context_window) - kPageReserve,
              .known = ctx.services.known()};
    if (ctx.step != nullptr) {
        const auto left = ctx.step->left();
        page.bytes = std::min(page.bytes, left > kPageReserve ? left - kPageReserve : 0);
    }
    return page;
}

ToolResult budget_spent(const std::filesystem::path& path, std::int64_t offset) {
    return ok(std::format("[this step's output budget is spent by the other calls in it; read {} "
                          "again (offset={}) in your next step]",
                          path.string(),
                          offset));
}

// Shown, so recorded as read; a result spilled anyway (executor, loop) un-reads the path. One with
// a secret taken out is enough for an edit, but a write from it would lose the secret, and no page
// without it makes up for that.
ToolResult shown(Ctx& ctx,
                 const std::filesystem::path& path,
                 std::uint64_t hash,
                 const std::optional<FileStamp>& stamp,
                 PageText page) {
    const auto before = ctx.agent.files.seen_as(path);
    const bool lacked =
        before && before->op == FileOp::read && !before->whole && before->hash == hash;
    ctx.agent.files.record(path, hash, stamp, FileOp::read, page.whole && !lacked);
    ToolResult r = ok(std::move(page.text));
    r.forget_on_spill.push_back(path);
    return r;
}

SpawnSpec git_spec(const Ctx& ctx, std::vector<std::string> argv) {
    SpawnSpec spec;
    spec.argv = std::move(argv);
    spec.cwd = ctx.repo_root.empty() ? ctx.cwd : ctx.repo_root;
    spec.separate_stderr = true; // git's complaint is the error; stdout is data (or a file)
    // A path is a path: `[id].tsx` must not match `i.tsx` as a pathspec pattern would.
    spec.env = child_environment(
        ChildEnv{.strip = ctx.services.secret_env, .set = {"GIT_LITERAL_PATHSPECS=1"}});
    spec.hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit};
    spec.known = ctx.services.known();
    return spec;
}

struct Churn {
    std::uint64_t added = 0;
    std::uint64_t removed = 0;
    bool binary = false;
    std::string path;
};

// `git diff --numstat -z` → one entry per file.
std::vector<Churn> parse_numstat(std::string_view out) {
    std::vector<Churn> files;
    while (!out.empty()) {
        const auto z = out.find('\0');
        const auto rec = out.substr(0, z);
        out.remove_prefix(z == std::string_view::npos ? out.size() : z + 1);
        const auto t1 = rec.find('\t');
        const auto t2 = t1 == std::string_view::npos ? t1 : rec.find('\t', t1 + 1);
        if (t2 == std::string_view::npos) {
            continue;
        }
        Churn c;
        const auto a = rec.substr(0, t1);
        const auto r = rec.substr(t1 + 1, t2 - t1 - 1);
        c.binary = a == "-";
        std::from_chars(a.data(), a.data() + a.size(), c.added);
        std::from_chars(r.data(), r.data() + r.size(), c.removed);
        c.path = std::string(rec.substr(t2 + 1));
        files.push_back(std::move(c));
    }
    return files;
}

// A page of a file over kMapAboveBytes and what it was read from. Pure, for the blocking pool: it
// touches no AgentState (the caller records `seen` on its strand).
struct MappedPage {
    ToolResult result{};
    std::optional<Digest> seen{}; // a text page was shown: its file's hash and stamp
    bool whole = true;            // PageText::whole
};

enum class Images : std::uint8_t { no, yes };

// The file mapped, never loaded whole; an image (when asked for) is copied out because the model
// takes it whole. The caller sent PDFs and binaries elsewhere.
MappedPage page_mapped(const std::filesystem::path& path,
                       std::int64_t offset,
                       std::int64_t limit,
                       Page page,
                       Images images,
                       const std::stop_token& stop,
                       std::string call = {}) {
    auto file = MappedFile::open(path);
    if (!file) {
        return {.result = fail(file.error())};
    }
    if (images == Images::yes) {
        auto sniff = file->copy(0, kBinarySniffBytes);
        if (!sniff) {
            return {.result = fail(sniff.error())};
        }
        if (const auto type = image_type(*sniff); !type.empty()) {
            if (file->size() > kMaxImageBytes) {
                return {.result = fail(
                            std::format("{}: {} image of {} bytes is too large to show (max {})",
                                        path.string(),
                                        type,
                                        file->size(),
                                        kMaxImageBytes))};
            }
            auto bytes = file->copy(0, kMaxImageBytes);
            if (!bytes) {
                return {.result = fail(bytes.error())};
            }
            return {.result = image_result(path, type, *bytes)};
        }
    }
    if (stop.stop_requested()) {
        return {.result = fail("cancelled")};
    }
    auto index = line_index(*file);
    if (!index) {
        return {.result = fail(index.error())};
    }
    auto text = numbered(*file, **index, offset, limit, page, std::move(call));
    if (!text) {
        return {.result = fail(text.error())};
    }
    return {.result = ok(std::move(text->text)),
            .seen = Digest{.hash = (*index)->hash, .stamp = file->stamp()},
            .whole = text->whole};
}

boost::asio::awaitable<ToolResult>
read_diff(const Args& args, Ctx& ctx, std::string range, std::int64_t offset, std::int64_t limit) {
    if (range.empty() || range.starts_with('-') || std::ranges::any_of(range, [](char c) {
            return std::isspace(static_cast<unsigned char>(c)) != 0;
        })) {
        co_return fail(std::format("diff \"{}\": give a range like main..HEAD or HEAD~3", range));
    }
    const auto page = page_of(ctx);
    if (page.bytes < kMinPage) {
        co_return budget_spent(std::format("diff {}", range), offset);
    }
    if (!args.contains("path")) {
        // Named locals: GCC ICEs on a braced temporary inside co_await.
        auto spec = git_spec(ctx, {"git", "diff", "--numstat", "-z", "--no-renames", range, "--"});
        auto out = co_await run_command(std::move(spec), kMaxDiffList, kGitDeadline);
        if (!out) {
            co_return fail(out.error());
        }
        if (out->exit_code != 0) {
            co_return fail(
                std::format("git diff {} failed (exit {}): {}", range, out->exit_code, out->err));
        }
        auto files = parse_numstat(out->out);
        offset = first_line_of(offset, files.size());
        std::ranges::stable_sort(files, [](const Churn& a, const Churn& b) {
            return a.added + a.removed > b.added + b.removed;
        });
        std::uint64_t added = 0;
        std::uint64_t removed = 0;
        for (const auto& f : files) {
            added += f.added;
            removed += f.removed;
        }
        std::string text =
            std::format("diff {}: {} files, +{} −{}, by churn{}\n",
                        range,
                        files.size(),
                        added,
                        removed,
                        out->truncated ? " (the list was cut: narrow the range)" : "");
        Pager pager(offset, limit, less(page, text.size()), std::format("diff: \"{}\"", range));
        for (std::size_t i = static_cast<std::size_t>(offset - 1); i < files.size(); ++i) {
            const auto& f = files[i];
            const auto row = f.binary ? std::format("binary {}", f.path)
                                      : std::format("+{} −{} {}", f.added, f.removed, f.path);
            if (!pager.add(static_cast<std::int64_t>(i + 1), row, row.size())) {
                break;
            }
        }
        if (files.empty()) {
            co_return ok(std::format("diff {}: no changes", range));
        }
        text += std::move(pager).finish(files.size(), "the range", "files");
        // The next call, concrete: the file with the most churn first.
        const auto top = std::ranges::find_if(files, [](const Churn& f) { return !f.binary; });
        if (top != files.end()) {
            text += std::format(
                "\n[a file's hunks: read {{diff: \"{}\", path: \"{}\"}}]", range, top->path);
        }
        co_return ok(std::move(text));
    }
    // One file's hunks: git writes them to a file, paged like any file (no size limit, no RAM).
    const auto path = ctx.resolve(args.at("path").as_string());
    const auto dir = ctx.scratch_dir / "diff";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        co_return fail(std::format("{}: {}", dir.string(), ec.message()));
    }
    const auto saved =
        dir / std::format("{:016x}.diff",
                          hash_bytes(std::format(
                              "{}\n{}\n{}", ctx.repo_root.string(), range, path.string())));

    // Written whole to a file of this call's own, then renamed in: a concurrent read of the same
    // diff only ever sees a complete file. Mode 0600 whatever the umask: a patch may hold private
    // lines.
    std::string name = saved.string() + ".XXXXXX";
    if (!UniqueFd(::mkostemp(name.data(), O_CLOEXEC))) {
        co_return fail(std::format("{}: {}", name, std::generic_category().message(errno)));
    }
    TempFile temp(std::move(name));
    static constexpr std::string_view kDiffToFile =
        R"(exec git diff --no-color --no-ext-diff "$1" -- "$2" > "$3")";
    auto spec = git_spec(
        ctx,
        {"sh", "-c", std::string(kDiffToFile), "sh", range, path.string(), temp.path().string()});
    auto out = co_await run_command(std::move(spec), 64UZ * 1024, kGitDeadline);
    if (!out) {
        co_return fail(out.error());
    }
    if (out->exit_code != 0) {
        co_return fail(std::format("git diff {} -- {} failed (exit {}): {}",
                                   range,
                                   path.string(),
                                   out->exit_code,
                                   out->err));
    }
    if (::rename(temp.path().c_str(), saved.c_str()) != 0) {
        co_return fail(
            std::format("{}: {}", saved.string(), std::generic_category().message(errno)));
    }
    temp.keep();
    const auto header =
        std::format("diff {} -- {} (saved to {}):\n", range, path.string(), saved.string());
    if (std::filesystem::file_size(saved, ec) == 0 && !ec) {
        co_return ok(std::format("diff {}: no change to {}", range, path.string()));
    }
    auto work = [saved,
                 offset,
                 limit,
                 page = less(page, header.size()),
                 call = std::format("diff: \"{}\", path: \"{}\"",
                                    range,
                                    std::string_view(args.at("path").as_string()))](
                    const std::stop_token& stop) {
        return page_mapped(saved, offset, limit, page, Images::no, stop, call);
    };
    auto done = co_await offload(ctx.services.blocking, std::move(work));
    if (done.result.is_error) {
        co_return std::move(done.result);
    }
    co_return ok(header + done.result.content);
}

boost::asio::awaitable<ToolResult> read_mapped(Ctx& ctx,
                                               const std::filesystem::path& path,
                                               std::int64_t offset,
                                               std::int64_t limit,
                                               Page page) {
    auto work = [path, offset, limit, page](const std::stop_token& stop) {
        return page_mapped(path, offset, limit, page, Images::yes, stop);
    };
    auto done = co_await offload(ctx.services.blocking, std::move(work));
    if (!done.seen) {
        co_return std::move(done.result);
    }
    PageText text{.text = std::move(done.result.content), .whole = done.whole};
    co_return shown(ctx, path, done.seen->hash, done.seen->stamp, std::move(text));
}

boost::asio::awaitable<ToolResult> read_pdf(Ctx& ctx,
                                            const std::filesystem::path& path,
                                            std::uint64_t size,
                                            std::int64_t offset,
                                            std::int64_t limit,
                                            Page page) {
    if (find_program("pdftotext").empty()) {
        co_return fail(std::format("{} is a PDF ({} bytes) and pdftotext is not installed "
                                   "(poppler-utils); install it to read PDFs",
                                   path.string(),
                                   size));
    }
    // Built as a named local: GCC ICEs on a braced aggregate temporary inside co_await.
    SpawnSpec spec;
    spec.argv = {"pdftotext", "-layout", path.string(), "-"};
    spec.cwd = ctx.cwd;
    spec.env = child_environment(ChildEnv{.strip = ctx.services.secret_env, .set = {}});
    spec.hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit};
    auto text = co_await run_command(std::move(spec), kMaxPdfText, kPdfDeadline);
    if (!text) {
        co_return fail(text.error());
    }
    if (text->exit_code != 0) {
        co_return fail(std::format(
            "pdftotext {} failed (exit {}): {}", path.string(), text->exit_code, text->err));
    }
    if (std::ranges::all_of(
            text->out, [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; })) {
        // A scan: pictures of pages, no text layer.
        co_return fail(std::format(
            "{} is a PDF ({} bytes) with no text layer (a scan); to see a page, render it and "
            "read the picture: `pdftoppm -png -r 100 -f 1 -l 1 {} page` makes page-1.png",
            path.string(),
            size,
            path.string()));
    }
    auto shown_text = std::format(
        "PDF {} as text:\n{}", path.string(), numbered(text->out, offset, limit, page).text);
    if (text->truncated) {
        shown_text += std::format("\n[the extracted text was cut at {} bytes: later pages are not "
                                  "available here; run `pdftotext -f N -l M {} -` through bash for "
                                  "them]",
                                  kMaxPdfText,
                                  path.string());
    }
    co_return ok(std::move(shown_text));
}

boost::asio::awaitable<ToolResult> run_read(const Args& args, Ctx& ctx) {
    // Negative: from the end (first_line_of), once the number of lines is known.
    const auto offset = args.contains("offset") ? args.at("offset").as_int64() : 1;
    const auto limit = args.contains("limit")
                           ? std::max<std::int64_t>(args.at("limit").as_int64(), 1)
                           : kDefaultLimit;
    if (args.contains("diff")) {
        co_return co_await read_diff(
            args, ctx, std::string(args.at("diff").as_string()), offset, limit);
    }
    if (!args.contains("path")) {
        co_return fail("read needs path (a file or directory), or diff (a range like main..HEAD)");
    }
    const auto path = ctx.resolve(args.at("path").as_string());
    if (search::in_lol_state(path)) {
        co_return fail(search::lol_state_refused(args.at("path").as_string()));
    }
    std::error_code ec;
    const auto status = std::filesystem::status(path, ec);
    if (!std::filesystem::exists(status)) {
        co_return fail(missing(path, ctx.cwd));
    }
    if (std::filesystem::is_directory(status)) {
        co_return listing(path);
    }
    if (!std::filesystem::is_regular_file(status)) {
        co_return fail(std::format("{} is not a regular file", path.string()));
    }
    const auto page = page_of(ctx);
    if (page.bytes < kMinPage) {
        co_return budget_spent(path, offset);
    }
    // Small files are loaded with plain reads (procfs files say size 0 and cannot be mapped); a
    // big one is mapped without loading any of it, and so is a small one that grew past the cap.
    const auto stat_size = std::filesystem::file_size(path, ec);
    std::optional<std::string> loaded_small;
    if (ec || stat_size <= kMapAboveBytes) {
        auto loaded = read_file_upto(path, kMapAboveBytes);
        if (!loaded) {
            co_return fail(loaded.error());
        }
        loaded_small = std::move(*loaded);
    }
    if (!loaded_small) {
        auto sniff = MappedFile::open(path);
        if (!sniff) {
            co_return fail(sniff.error());
        }
        auto head = sniff->copy(0, kBinarySniffBytes);
        if (!head) {
            co_return fail(head.error());
        }
        if (head->starts_with("%PDF-")) {
            co_return co_await read_pdf(ctx, path, sniff->size(), offset, limit, page);
        }
        if (image_type(*head).empty() && looks_binary(*head)) {
            co_return fail(not_text(path, *head, sniff->size()));
        }
        co_return co_await read_mapped(ctx, path, offset, limit, page);
    }
    const std::string_view bytes = *loaded_small;
    if (const auto type = image_type(bytes); !type.empty()) {
        co_return image_result(path, type, bytes);
    }
    if (bytes.starts_with("%PDF-")) {
        co_return co_await read_pdf(ctx, path, bytes.size(), offset, limit, page);
    }
    if (looks_binary(bytes)) {
        co_return fail(not_text(path, bytes, bytes.size()));
    }
    co_return shown(
        ctx, path, hash_bytes(bytes), stamp_of(path), numbered(bytes, offset, limit, page));
}

} // namespace

Tool read_tool() {
    return Tool{
        .name = "read",
        .description =
            "Read a file as `N: text` lines, a directory as a listing, an image or a PDF. A "
            "long file says how to continue.",
        .schema = schema(R"json({
            "type": "object",
            "properties": {
                "path": {"type": "string"},
                "offset": {"type": "integer", "description": "first line; -50: the last 50"},
                "limit": {"type": "integer", "description": "lines, default 2000"},
                "diff": {"type": "string", "description": "base..head: files by churn; with path, its hunks"}
            }
        })json"),
        .run = run_read,
    };
}

} // namespace lol::tools
