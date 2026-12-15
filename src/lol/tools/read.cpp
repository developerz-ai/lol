// read (contracts § 3): `N: text` lines through an mmap view (no copy of big files), offset/limit
// paging; images → an Image part; PDFs → text via pdftotext; directories → a capped listing; a
// missing path → "did you mean" siblings. Records what it saw for the stale-read guard.

#include "lol/tools/builtin.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace lol::tools {

namespace {

using std::chrono::milliseconds;

constexpr std::int64_t kDefaultLimit = 2000;
constexpr std::size_t kMaxLineChars = 2000;
// Under the 50 KB result cap: page, never spill.
constexpr std::size_t kMaxOutputBytes = 48UZ * 1024;
constexpr std::size_t kMaxListing = 200;
constexpr std::size_t kMaxSuggestions = 5;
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

std::size_t distance(std::string_view a, std::string_view b) {
    std::vector<std::size_t> row(b.size() + 1);
    for (std::size_t j = 0; j <= b.size(); ++j) {
        row[j] = j;
    }
    for (std::size_t i = 1; i <= a.size(); ++i) {
        std::size_t diag = row[0];
        row[0] = i;
        for (std::size_t j = 1; j <= b.size(); ++j) {
            const auto up = row[j];
            const auto lower = [](char c) { return std::tolower(static_cast<unsigned char>(c)); };
            row[j] = std::min(
                {row[j] + 1, row[j - 1] + 1, diag + (lower(a[i - 1]) == lower(b[j - 1]) ? 0 : 1)});
            diag = up;
        }
    }
    return row[b.size()];
}

std::string missing(const std::filesystem::path& path) {
    std::error_code ec;
    const auto parent = path.parent_path();
    if (!std::filesystem::is_directory(parent, ec)) {
        return std::format("{} does not exist (nor does {})", path.string(), parent.string());
    }
    const auto want = path.filename().string();
    std::vector<std::pair<std::size_t, std::string>> scored;
    for (const auto& e : std::filesystem::directory_iterator(parent, ec)) {
        auto name = e.path().filename().string();
        const auto d = distance(want, name);
        const bool close = d <= std::max<std::size_t>(2, want.size() / 3) ||
                           name.starts_with(want) || want.starts_with(name);
        if (close) {
            scored.emplace_back(d, std::move(name));
        }
    }
    std::ranges::sort(scored);
    if (scored.empty()) {
        return std::format("{} does not exist", path.string());
    }
    std::string out = std::format("{} does not exist; did you mean:", path.string());
    for (std::size_t i = 0; i < std::min(scored.size(), kMaxSuggestions); ++i) {
        out += std::format("\n  {}", (parent / scored[i].second).string());
    }
    return out;
}

ToolResult listing(const std::filesystem::path& dir) {
    std::error_code ec;
    std::vector<std::string> names;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
        auto name = e.path().filename().string();
        std::error_code tec;
        if (e.is_directory(tec) && !e.is_symlink(tec)) {
            name += '/';
        }
        names.push_back(std::move(name));
    }
    if (ec) {
        return fail(std::format("{}: {}", dir.string(), ec.message()));
    }
    std::ranges::sort(names);
    std::string out = std::format("{}/ ({} entries)", dir.string(), names.size());
    for (std::size_t i = 0; i < std::min(names.size(), kMaxListing); ++i) {
        out += "\n" + names[i];
    }
    if (names.size() > kMaxListing) {
        out += std::format("\n… {} more; use glob to narrow", names.size() - kMaxListing);
    }
    return ok(std::move(out));
}

// `N: text` for lines [offset, offset+limit) of text, paged by bytes too.
std::string numbered(std::string_view text, std::int64_t offset, std::int64_t limit) {
    if (text.starts_with("\xEF\xBB\xBF")) {
        text.remove_prefix(3); // shown without the BOM; edit/write keep it
    }
    std::string out;
    std::int64_t line = 0;
    std::size_t pos = 0;
    std::int64_t shown = 0;
    std::int64_t next = 0; // first line not shown, 0 = all shown
    while (pos < text.size()) {
        const auto nl = text.find('\n', pos);
        const auto end = nl == std::string_view::npos ? text.size() : nl;
        ++line;
        if (line >= offset) {
            if (shown >= limit || out.size() >= kMaxOutputBytes) {
                next = line;
                break;
            }
            auto content = text.substr(pos, end - pos);
            if (content.ends_with('\r')) {
                content.remove_suffix(1);
            }
            if (content.size() > kMaxLineChars) {
                // Back to a character boundary: never half a UTF-8 sequence in the output.
                auto cut = kMaxLineChars;
                while (cut > 0 && (static_cast<unsigned char>(content[cut]) & 0xC0U) == 0x80U) {
                    --cut;
                }
                out += std::format("{}: {} … [line cut at {} of {} chars]\n",
                                   line,
                                   content.substr(0, cut),
                                   cut,
                                   content.size());
            } else {
                out += std::format("{}: {}\n", line, content);
            }
            ++shown;
        }
        pos = end + 1;
    }
    if (shown == 0) {
        return line == 0 ? std::string("(empty file)")
                         : std::format(
                               "(offset {} is past the end: the file has {} lines)", offset, line);
    }
    if (next != 0) {
        out += std::format("… more lines follow; continue with offset={}", next);
    } else {
        out.pop_back();
    }
    return out;
}

boost::asio::awaitable<ToolResult> run_read(const Args& args, Ctx& ctx) {
    const auto path = ctx.resolve(args.at("path").as_string());
    const auto offset =
        args.contains("offset") ? std::max<std::int64_t>(args.at("offset").as_int64(), 1) : 1;
    const auto limit = args.contains("limit")
                           ? std::max<std::int64_t>(args.at("limit").as_int64(), 1)
                           : kDefaultLimit;
    std::error_code ec;
    const auto status = std::filesystem::status(path, ec);
    if (!std::filesystem::exists(status)) {
        co_return fail(missing(path));
    }
    if (std::filesystem::is_directory(status)) {
        co_return listing(path);
    }
    if (!std::filesystem::is_regular_file(status)) {
        co_return fail(std::format("{} is not a regular file", path.string()));
    }
    // Plain reads, never a mapping: a file another process truncates while it is read must give
    // short data, not SIGBUS.
    const auto size = std::filesystem::file_size(path, ec);
    if (!ec && size > kMaxReadBytes) {
        co_return fail(std::format("{} is {} bytes; read loads at most {} bytes. Use grep on it, "
                                   "or bash (sed -n 'A,Bp', tail -n) for a slice",
                                   path.string(),
                                   size,
                                   kMaxReadBytes));
    }
    auto file = read_file(path, kMaxReadBytes);
    if (!file) {
        co_return fail(file.error());
    }
    const std::string_view bytes = *file;
    if (const auto type = image_type(bytes); !type.empty()) {
        if (bytes.size() > kMaxImageBytes) {
            co_return fail(std::format("{}: {} image of {} bytes is too large to show (max {})",
                                       path.string(),
                                       type,
                                       bytes.size(),
                                       kMaxImageBytes));
        }
        ToolResult r =
            ok(std::format("image {} ({}, {} bytes)", path.string(), type, bytes.size()));
        r.image = Image{.media_type = std::string(type), .base64 = base64(bytes)};
        co_return r;
    }
    if (bytes.starts_with("%PDF-")) {
        if (find_program("pdftotext").empty()) {
            co_return fail(std::format("{} is a PDF ({} bytes) and pdftotext is not installed "
                                       "(poppler-utils); install it to read PDFs",
                                       path.string(),
                                       bytes.size()));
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
        auto shown =
            std::format("PDF {} as text:\n{}", path.string(), numbered(text->out, offset, limit));
        if (text->truncated) {
            shown += std::format("\n[the extracted text was cut at {} bytes: later pages are not "
                                 "available here; run `pdftotext -f N -l M {} -` through bash for "
                                 "them]",
                                 kMaxPdfText,
                                 path.string());
        }
        co_return ok(std::move(shown));
    }
    if (looks_binary(bytes)) {
        co_return fail(
            std::format("{} is a binary file ({} bytes); not shown", path.string(), bytes.size()));
    }
    ctx.agent.files.record(path, bytes, FileOp::read);
    co_return ok(numbered(bytes, offset, limit));
}

} // namespace

Tool read_tool() {
    return Tool{
        .name = "read",
        .description =
            "Read a file as `N: text` lines (strip the `N: ` prefix before using text in edit). "
            "Pages: offset (1-based line) and limit (default 2000); a longer file ends with "
            "\"continue with offset=N\". Images are returned as images, PDFs as text, a directory "
            "as a listing. Read a file before you edit or overwrite it.",
        .schema = schema(R"json({
            "type": "object",
            "properties": {
                "path": {"type": "string", "description": "file or directory, absolute or relative to the cwd"},
                "offset": {"type": "integer", "description": "first line to show, 1-based (default 1)"},
                "limit": {"type": "integer", "description": "how many lines (default 2000)"}
            },
            "required": ["path"]
        })json"),
        .run = run_read,
    };
}

} // namespace lol::tools
