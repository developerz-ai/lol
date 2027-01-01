// fetch (contracts § 3 + § 3a): many URLs in parallel, a real browser's headers and cookies, main
// content as markdown, the full text saved under tmp/lol/web/, an optional `question` pass.

#include "lol/tools/web/fetch.hpp"

#include "lol/config/scrub.hpp"
#include "lol/guards/shell.hpp"
#include "lol/simd/utf8.hpp"
#include "lol/tools/executor.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/web/charset.hpp"
#include "lol/tools/web/chrome.hpp"
#include "lol/tools/web/host.hpp"
#include "lol/tools/web/html.hpp"
#include "lol/tools/web/summarizer.hpp"
#include "lol/tools/workers.hpp"

#include <openssl/evp.h>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/monotonic_resource.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <boost/url/pct_string_view.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <exception>
#include <format>
#include <limits>
#include <mutex>
#include <optional>
#include <ranges>
#include <string_view>
#include <system_error>
#include <utility>

namespace lol::tools::web {

namespace asio = boost::asio;
namespace json = boost::json;

namespace {

constexpr std::size_t kMaxHosts = 256;
// One page, as much as is shown of it: what most pages are, and 8k tokens. The rest is named by its
// sections, each one `read` away.
constexpr std::size_t kShownBytes = 32UZ * 1024;
constexpr std::size_t kSectionName = 100;
constexpr std::size_t kTinyBody = 2048;
constexpr std::chrono::milliseconds kPdfDeadline{60'000};
constexpr std::size_t kMaxPicture = 5UZ * 1024 * 1024; // as read: what a provider takes
constexpr std::size_t kNoText = 50;                    // fewer visible bytes: an empty page

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(
        out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool is_redirect(int status) {
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

bool looks_html(std::string_view content_type, std::string_view body) {
    if (content_type.find("html") != std::string_view::npos) {
        return true;
    }
    if (!content_type.empty()) {
        return false;
    }
    const auto head = lower(body.substr(0, 512));
    return head.find("<html") != std::string::npos ||
           head.find("<!doctype html") != std::string::npos;
}

// The document on lines of its own, its numbers and keys as sent: a value of its own type would
// rewrite some (1.10, an id past 2^64, a key given twice). Not JSON, or so deep that it would be
// mostly indentation: nothing.
std::optional<std::string> pretty_json(std::string_view body) {
    {
        json::monotonic_resource memory; // freed at once, however deep the document
        boost::system::error_code ec;
        constexpr std::size_t kDeep = 100; // a syntax tree's; the parser recurses, so no more
        (void)json::parse(body, ec, &memory, {.max_depth = kDeep});
        if (ec) {
            return std::nullopt;
        }
    }
    const auto limit = body.size() * 16 + 4096;
    std::string out;
    std::size_t depth = 0;
    const auto line = [&] { out.append("\n").append(depth * 2, ' '); };
    for (std::size_t i = 0; i < body.size() && out.size() < limit; ++i) {
        const char c = body[i];
        if (c == '"') {
            auto end = i + 1;
            while (body[end] != '"') {
                end += body[end] == '\\' ? 2UZ : 1UZ;
            }
            const auto quoted = body.substr(i, end - i + 1);
            out += quoted.contains('\\') ? json::serialize(json::parse(quoted)) : quoted;
            i = end;
        } else if (c == '{' || c == '[') {
            out += c;
            if (const auto next = body.find_first_not_of(" \t\r\n", i + 1);
                body[next] == '}' || body[next] == ']') {
                out += body[next];
                i = next;
            } else {
                ++depth;
                line();
            }
        } else if (c == '}' || c == ']') {
            --depth;
            line();
            out += c;
        } else if (c == ',') {
            out += c;
            line();
        } else if (c == ':') {
            out += ": ";
        } else if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            out += c;
        }
    }
    return out.size() < limit ? std::optional(std::move(out)) : std::nullopt;
}

std::string hex_id(std::string_view s) {
    return std::format("{:016x}", hash_bytes(s));
}

std::expected<std::filesystem::path, std::string>
save(const std::filesystem::path& dir, const std::string& name, std::string_view content) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        return std::unexpected(std::format("{}: {}", dir.string(), ec.message()));
    }
    auto path = dir / name;
    if (auto w = write_private(path, content); !w) {
        return std::unexpected(w.error());
    }
    return path;
}

std::string base64(std::string_view bytes) {
    std::string out(4 * ((bytes.size() + 2) / 3), '\0');
    const auto n = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out.data()),
                                   reinterpret_cast<const unsigned char*>(bytes.data()),
                                   static_cast<int>(bytes.size()));
    out.resize(static_cast<std::size_t>(std::max(n, 0)));
    return out;
}

std::string with_login(std::string url, std::string_view login) {
    if (!login.empty()) {
        url.insert(url.find("://") + 3, std::format("{}@", login));
    }
    return url;
}

// The scheme, host and port of a URL without a login.
std::string origin_of(std::string_view url) {
    return lower(url.substr(0, url.find_first_of("/?#", url.find("://") + 3)));
}

std::string basic_auth(std::string_view login) {
    const auto encoded = boost::urls::make_pct_string_view(login);
    auto words = encoded ? encoded->decode() : std::string(login);
    if (!login.contains(':')) {
        words += ':'; // no password: the token of `https://<token>@host/`
    }
    return "Basic " + base64(words);
}

// One request, the body with it, over in `limit`. The transport ends a server that is silent, but
// not one that says something now and then for ever.
asio::awaitable<std::expected<HttpResponse, std::string>>
within(Http& http, HttpRequest req, std::chrono::milliseconds limit) {
    struct SoFar {
        std::size_t bytes = 0;
        bool events = false;
    };

    const auto so_far = std::make_shared<SoFar>();
    req.enough = [so_far](std::string_view body) {
        constexpr std::array<std::string_view, 5> kFields{":", "data:", "event:", "id:", "retry:"};
        so_far->bytes = body.size();
        so_far->events = std::ranges::any_of(
            kFields, [body](std::string_view field) { return body.starts_with(field); });
        return false;
    };
    const auto url = req.url;
    asio::steady_timer timer(co_await asio::this_coro::executor, limit);
    using namespace asio::experimental::awaitable_operators;
    auto raced = co_await (http.request(std::move(req)) ||
                           timer.async_wait(asio::as_tuple(asio::use_awaitable)));
    if (raced.index() == 0) {
        co_return std::get<0>(std::move(raced));
    }
    if (std::get<0>(std::get<1>(raced)) == asio::error::operation_aborted) {
        co_return std::unexpected(std::string("cancelled")); // the caller was
    }
    co_return std::unexpected(std::format(
        "not at its end after {} s and {} bytes: {}. For what it says at first, bash: `curl -sN -m "
        "10 {}`",
        std::chrono::duration_cast<std::chrono::seconds>(limit).count(),
        so_far->bytes,
        so_far->events
            ? "it is an endless stream (server-sent events), not a page"
            : "it is an endless stream (a live log, a camera), or its server is very slow",
        guards::shell_word(url)));
}

struct Item {
    std::string text; // the head, when there is a page
    bool ok = false;
    std::string page{};           // its text, all of it
    std::filesystem::path file{}; // where that text is saved; empty when it is not
};

// Where the code blocks of a Markdown text are, told line by line.
class Fence {
public:
    // Whether the line is part of a code block.
    bool take(std::string_view line) {
        // In a list or a quote it starts after the mark, which the lines below it do not have.
        const auto marks = std::string_view(" >-0123456789.").substr(0, open_ > 0 ? 2UZ : 14UZ);
        line.remove_prefix(std::min(line.find_first_not_of(marks), line.size()));
        const auto ticks = std::min(line.find_first_not_of('`'), line.size());
        if (open_ == 0 && ticks >= 3 && !line.substr(ticks).contains('`')) {
            open_ = ticks;
            return true;
        }
        const bool code = open_ > 0;
        if (code && ticks >= open_ && ticks == line.size()) {
            open_ = 0;
        }
        return code;
    }

    // What closes the block that is open; empty outside of one.
    [[nodiscard]] std::string end() const { return std::string(open_, '`'); }

private:
    std::size_t open_ = 0;
};

// `page` cut to `limit` bytes at the end of a block or a line, then the sections left out (at most
// `names` bytes of them), each by its line in `file`, which holds the page whole.
std::string shown_part(std::string_view page,
                       std::size_t limit,
                       std::size_t names,
                       const std::filesystem::path& file,
                       const config::Scrubber* known) {
    if (page.size() <= limit) {
        return std::string(page);
    }
    auto cut = page.rfind("\n\n", limit);
    if (cut == std::string_view::npos || cut < limit / 2) {
        cut = page.rfind('\n', limit);
    }
    if (cut == std::string_view::npos || cut < limit / 2) {
        cut = limit;
    }
    cut = config::first_bytes(page, cut, known).size();
    std::string sections;
    std::size_t more = 0;
    std::size_t next = 0; // the first line left out, or cut short
    std::size_t line = 0;
    std::size_t at = 0;
    Fence fence;
    std::string closing; // of the code block the cut falls in
    for (const auto part : std::views::split(page, '\n')) {
        const std::string_view text(part);
        ++line;
        const bool code = fence.take(text);
        if (at <= cut) {
            next = page[cut] == '\n' ? line + 1 : line;
            closing = fence.end();
        }
        if (at > cut && !code && text.starts_with('#')) {
            const auto name = std::format(
                "\n  line {}: {}", line, config::first_bytes(text, kSectionName, known));
            if (more == 0 && sections.size() + name.size() <= names) {
                sections += name;
            } else {
                ++more;
            }
        }
        at += text.size() + 1;
    }
    auto out = std::format("{}{}{}\n\n[left out: {} of {} KB",
                           page.substr(0, cut),
                           closing.empty() ? "" : "\n",
                           closing,
                           (page.size() - cut) / 1024,
                           page.size() / 1024);
    if (!file.empty()) {
        out += "; next: " + page_call(file, next);
    }
    if (!sections.empty()) {
        out += "; its sections:" + sections;
        out += more == 0 ? "" : std::format("\n  … {} more", more);
    }
    return out + "]";
}

// What each page may show of `room` bytes: the small ones whole, the others an equal share of what
// is left, never over kShownBytes.
std::vector<std::size_t> shares(const std::vector<Item>& items, std::size_t room) {
    std::vector<std::size_t> order(items.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::ranges::sort(order, {}, [&items](std::size_t i) { return items[i].page.size(); });
    std::vector<std::size_t> out(items.size());
    for (std::size_t k = 0; k < order.size(); ++k) {
        const auto fair = std::min(room / (order.size() - k), kShownBytes);
        out[order[k]] = fair;
        room -= std::min(items[order[k]].page.size(), fair);
    }
    return out;
}

// The one picture a result carries: the first URL's that has one. Only the best so far is
// encoded and held, so a call of many large pictures keeps one, not all of them.
class FirstPicture {
public:
    void offer(std::size_t index, std::string_view type, std::string_view bytes) {
        {
            const std::scoped_lock lock(mutex_);
            if (index >= index_) {
                return;
            }
        }
        auto encoded = base64(bytes); // outside the lock: megabytes
        const std::scoped_lock lock(mutex_);
        if (index < index_) {
            index_ = index;
            image_ = Image{.media_type = std::string(type), .base64 = std::move(encoded)};
        }
    }

    std::optional<Image> take() {
        const std::scoped_lock lock(mutex_);
        return std::exchange(image_, std::nullopt);
    }

private:
    std::mutex mutex_;
    std::size_t index_ = std::numeric_limits<std::size_t>::max();
    std::optional<Image> image_;
};

// The browser a call's pages fall back to: launched by the first page that needs it, shared by the
// call's other pages (tabs side by side, Browser::kTabs at once), closed when the call ends.
class Chrome {
public:
    Chrome(std::function<std::filesystem::path()> find,
           std::filesystem::path profile,
           SpawnHooks hooks,
           std::vector<std::string> secret_env,
           const config::Scrubber* known)
        : find_(std::move(find))
        , profile_(std::move(profile))
        , hooks_(std::move(hooks))
        , secret_env_(std::move(secret_env))
        , known_(known) {}

    asio::awaitable<std::expected<Browser*, std::string>> get() {
        const auto permit = co_await gate_.take();
        if (!tried_) {
            tried_ = true;
            auto exe = find_ ? find_() : std::filesystem::path();
            if (exe.empty()) {
                const bool rooted = co_await has_root(hooks_, secret_env_);
                browser_ = std::unexpected(
                    no_browser("no Chrome or Chromium", "install --with-deps chromium", rooted));
            } else {
                browser_ = co_await Browser::launch({.exe = std::move(exe),
                                                     .profile_dir = profile_,
                                                     .hooks = hooks_,
                                                     .secret_env = secret_env_,
                                                     .known = known_});
            }
        }
        if (!browser_) {
            co_return std::unexpected(browser_.error());
        }
        co_return browser_->get();
    }

    asio::awaitable<void> close() {
        if (browser_) {
            co_await (*browser_)->close();
        }
    }

private:
    std::function<std::filesystem::path()> find_;
    std::filesystem::path profile_;
    SpawnHooks hooks_;
    std::vector<std::string> secret_env_;
    const config::Scrubber* known_;
    Semaphore gate_{1};
    bool tried_ = false;
    std::expected<std::unique_ptr<Browser>, std::string> browser_ =
        std::unexpected(std::string("not launched"));
};

struct Request {
    std::shared_ptr<FetchState> state;
    std::shared_ptr<Chrome> chrome;
    Http* http = nullptr;
    Summarizer* summarizer = nullptr;
    SpawnHooks hooks;
    std::vector<std::string> secret_env; // kept from every program that opens a page
    const config::Scrubber* known = nullptr;
    std::shared_ptr<FirstPicture> picture;
    boost::asio::any_io_executor pool; // the blocking pool: page extraction runs there
    std::filesystem::path dir;         // <scratch>/web
    bool raw = false;
    std::string question;
};

asio::awaitable<std::string> pdf_text(const std::filesystem::path& pdf,
                                      SpawnHooks hooks,
                                      const std::vector<std::string>& secret_env,
                                      const config::Scrubber* known) {
    if (find_program("pdftotext").empty()) {
        co_return std::format(
            "PDF saved: {} (install pdftotext to read it as text, or read the file)", pdf.string());
    }
    SpawnSpec spec{.argv = {"pdftotext", "-layout", pdf.string(), "-"},
                   .cwd = pdf.parent_path(),
                   .env = child_environment({.strip = secret_env, .set = {}}),
                   .hooks = std::move(hooks)};
    auto out = co_await run_command(std::move(spec), known, 16UZ * 1024 * 1024, kPdfDeadline);
    if (!out) {
        co_return std::format("PDF saved: {} (pdftotext failed: {})", pdf.string(), out.error());
    }
    if (out->exit_code != 0) {
        co_return std::format("PDF saved: {} (pdftotext exit {}: {})",
                              pdf.string(),
                              out->exit_code,
                              out->err.shown());
    }
    if (out->out.find_first_not_of(" \t\r\n\f") == std::string::npos) {
        co_return std::format("PDF saved: {} (it holds no text: scanned pages)", pdf.string());
    }
    co_return out->out;
}

// A body to be read as text, whatever its bytes look like (UTF-16 has a NUL in every second one).
bool textual(std::string_view content_type) {
    return content_type.empty() || content_type.starts_with("text/") ||
           std::ranges::any_of(std::array<std::string_view, 4>{"json", "xml", "html", "javascript"},
                               [&](std::string_view t) { return content_type.contains(t); });
}

// A text to read, of which a part is worth something: none of a PDF, an archive or a picture is,
// whatever the server calls it.
bool is_page(std::string_view content_type, std::string_view body) {
    return textual(content_type) && !content_type.starts_with("image/") && !looks_binary(body) &&
           !body.starts_with("%PDF-");
}

std::string_view picture_type(std::string_view content_type) {
    for (const std::string_view t : {"image/png", "image/jpeg", "image/gif", "image/webp"}) {
        if (content_type.starts_with(t)) {
            return t;
        }
    }
    return {};
}

// A picture URL: saved with its own extension, and shown when a provider takes its size.
Item picture(const Request& req,
             std::size_t index,
             const Fetched& f,
             std::string_view type,
             const std::string& id) {
    const auto ext = type.substr(type.find('/') + 1);
    auto saved = save(req.dir, std::format("{}.{}", id, ext == "jpeg" ? "jpg" : ext), f.body);
    auto text =
        std::format("## {}\nstatus: {}\n[picture, {} bytes, {}] {}",
                    f.final_url,
                    f.status,
                    f.body.size(),
                    type,
                    saved ? "saved: " + saved->string() : "saving failed: " + saved.error());
    const bool shown = f.body.size() <= kMaxPicture;
    if (shown) {
        req.picture->offer(index, type, f.body);
    } else {
        text += std::format("\n(too large to show: over {} MB)", kMaxPicture / (1024UZ * 1024));
    }
    return Item{.text = std::move(text), .ok = f.status < 400 && (saved.has_value() || shown)};
}

// GitLab on a host of its own: its pages name it.
bool is_gitlab(std::string_view page) {
    return page.contains(R"(<meta content="GitLab" property="og:site_name">)");
}

// A file's page on GitHub or GitLab is an app around the text it shows: the URL of the text itself.
// Empty for any other page; `gitlab`: its host is known to be one.
std::string file_url(std::string_view url, bool gitlab = false) {
    const auto end = std::min(url.find_first_of("?#"), url.size());
    const auto page = url.substr(0, end);
    constexpr std::string_view kGitHub = "https://github.com/";
    constexpr std::string_view kBlob = "/blob/";
    constexpr std::string_view kGitLabBlob = "/-/blob/";
    auto at = std::string_view::npos;
    if (page.starts_with(kGitHub)) {
        // github.com/<owner>/<repo>/blob/<ref>/<path>: the third part, not a dir called blob.
        const auto repo = page.find('/', kGitHub.size());
        at = repo == std::string_view::npos ? repo : page.find('/', repo + 1);
        if (at == std::string_view::npos || !page.substr(at).starts_with(kBlob)) {
            return {};
        }
    } else {
        at = gitlab || page.starts_with("https://gitlab.com/") ? page.find(kGitLabBlob)
                                                               : std::string_view::npos;
        if (at == std::string_view::npos) {
            return {};
        }
        at += 2;
    }
    const auto file = page.substr(at + kBlob.size()); // <ref>/<path>, or it is no file's page
    return file.contains('/') ? std::format("{}/raw/{}", page.substr(0, at), file) : std::string();
}

// A challenge the browser did not pass, whatever its size: its title, and hardly any text.
bool challenge_shown(const Page& page) {
    const auto title = lower(page.title);
    return page.markdown.size() < kTinyBody &&
           (title.starts_with("just a moment") || title.starts_with("attention required"));
}

// extract(), on a page whose text loses its line breaks and tabs there: a configured key that has
// one is known to nobody then, so it goes first.
Page read_page(std::string_view html,
               std::string_view url,
               const config::Scrubber* known,
               std::stop_token stop) {
    if (known == nullptr) {
        return extract(html, url, true, std::move(stop));
    }
    auto found = known->find_lines(html);
    std::erase_if(found.spans, [html, known](const auto& span) {
        const auto key = html.substr(span.begin, span.end - span.begin);
        return key.find_first_of("\n\r\t") == std::string_view::npos || !known->holds_literal(key);
    });
    found.named.clear();
    return extract(config::Scrubber::without(html, found), url, true, std::move(stop));
}

// The page as headless Chrome renders it, extracted; why not when it cannot be.
struct Shown {
    Page page;
    std::string final_url;
    int status = 0;
};

asio::awaitable<std::expected<Shown, std::string>> through_chrome(const Request& req,
                                                                  const Fetched& plain) {
    auto browser = co_await req.chrome->get();
    if (!browser) {
        co_return std::unexpected(browser.error());
    }
    auto r = co_await (*browser)->render(with_login(plain.final_url, plain.login));
    if (!r) {
        co_return std::unexpected(r.error());
    }
    auto page = co_await offload(req.pool, [&r, known = req.known](std::stop_token stop) {
        return read_page(r->html, r->final_url, known, std::move(stop));
    });
    if (looks_blocked(200, "text/html", r->html) || challenge_shown(page)) {
        co_return std::unexpected(std::string("still a challenge page in headless Chrome"));
    }
    co_return Shown{.page = std::move(page),
                    .final_url = std::move(r->final_url),
                    .status = r->status != 0 ? r->status : 200};
}

asio::awaitable<Item> fetch_one(Request req, std::string url, std::size_t index) {
    url = full_url(url);
    const auto file = req.raw ? std::string() : file_url(url);
    auto got = co_await req.state->get(*req.http, file.empty() ? url : file, req.raw);
    if (!file.empty() && (!got || got->status >= 400)) { // the page may say more: a login, a 404
        got = co_await req.state->get(*req.http, url);
    } else if (file.empty() && !req.raw && got && is_gitlab(got->body)) {
        if (const auto text = file_url(got->final_url, true); !text.empty()) {
            if (auto shown = co_await req.state->get(*req.http, text);
                shown && shown->status < 400) {
                got = std::move(shown);
            }
        }
    }
    if (!got) {
        co_return Item{.text = std::format("## {}\nerror: {}", without_login(url), got.error()),
                       .ok = false};
    }
    const auto& f = *got;
    const auto type = lower(f.content_type);
    // Two URLs can land on one final URL with different bodies, a URL answers `raw` with another,
    // and what may be half a page is not the page: each keeps its own file.
    const auto id = hex_id(std::format(
        "{}{}{}\n{}", req.raw ? "raw " : "", f.maybe_cut ? "cut " : "", f.url, f.final_url));
    std::optional<Shown> shown;
    std::string via;  // how the page was read, when not by a plain request
    std::string note; // what the reader should know about the text below
    if (!req.raw && looks_blocked(f.status, type, f.body)) {
        auto r = co_await through_chrome(req, f);
        if (!r) {
            co_return Item{
                .text = std::format("## {}\nstatus: {}\nblocked ({}). A browser MCP server can do "
                                    "what lol cannot (logins, challenges): use its tool if one is "
                                    "configured, or add one to .mcp.json (Playwright MCP, Chrome "
                                    "DevTools MCP).",
                                    f.final_url,
                                    f.status,
                                    r.error()),
                .ok = false};
        }
        shown = std::move(*r);
        via = "headless Chrome: the plain request was blocked";
    }
    if (const auto pictured = picture_type(type); !shown && !pictured.empty()) {
        co_return picture(req, index, f, pictured, id);
    }
    std::string title;
    std::string content;
    std::string body = f.body;
    if (!shown && (textual(type) || !looks_binary(body)) &&
        !(req.raw && simd::valid_utf8(body) == body)) { // raw: as sent, when it can be shown so
        auto decoded = decode_body(body, type);
        body = std::move(decoded.text);
        note = std::move(decoded.note);
    }
    if (f.maybe_cut && !shown) {
        note +=
            std::format("{}its server closed without the word that this was all: the end may be "
                        "missing",
                        note.empty() ? "" : "; ");
    }
    auto where = f.final_url; // of what is shown: Chrome may land elsewhere
    auto status = f.status;
    std::string ext = "md";
    const bool pdf_body =
        type.find("application/pdf") != std::string::npos || f.body.starts_with("%PDF-");
    if (shown) {
        title = std::move(shown->page.title);
        content = std::move(shown->page.markdown);
        where = std::move(shown->final_url);
        status = shown->status;
    } else if (req.raw && (pdf_body || looks_binary(body))) {
        // raw: no extraction. A body that is not text is saved and pointed at, never decoded.
        auto bin = save(req.dir, id + (pdf_body ? ".pdf" : ".bin"), f.body);
        co_return Item{
            .text = std::format("## {}\nstatus: {}\n[{} bytes, {}] {}",
                                f.final_url,
                                f.status,
                                f.body.size(),
                                f.content_type.empty() ? "unknown type" : f.content_type,
                                bin ? "saved: " + bin->string() : "saving failed: " + bin.error()),
            .ok = f.status < 400 && bin.has_value()}; // unsaved, the body reached no one
    } else if (!req.raw && pdf_body) {                // raw: the body as is (the last branch)
        auto pdf = save(req.dir, id + ".pdf", f.body);
        if (!pdf) {
            co_return Item{
                .text = std::format("## {}\nerror: saving the PDF: {}", f.final_url, pdf.error()),
                .ok = false};
        }
        content = co_await pdf_text(*pdf, req.hooks, req.secret_env, req.known);
        ext = "txt";
    } else if (!req.raw && type.find("json") != std::string::npos) {
        content = pretty_json(body).value_or(body);
        ext = "json";
    } else if (!req.raw && looks_html(type, body)) {
        // Off the agent's strand: a page of megabytes must not hold the agent's other calls.
        auto page =
            co_await offload(req.pool, [&body, &f, known = req.known](std::stop_token stop) {
                return read_page(body, f.final_url, known, std::move(stop));
            });
        title = std::move(page.title);
        content = std::move(page.markdown);
        const auto visible =
            std::ranges::count_if(content, [](unsigned char c) { return std::isspace(c) == 0; });
        if (static_cast<std::size_t>(visible) < kNoText &&
            lower(body).find("<script") != std::string::npos) {
            if (auto r = co_await through_chrome(req, f); r && !r->page.markdown.empty()) {
                title = r->page.title.empty() ? title : std::move(r->page.title);
                content = std::move(r->page.markdown);
                where = std::move(r->final_url);
                status = r->status;
                via = "headless Chrome: the page builds itself with JavaScript";
                note.clear();
            } else {
                // A look is the same browser: worth a call only where this one got the page.
                const auto failed =
                    r ? std::format("headless Chrome shows no text in it either; see it with web "
                                    "{{urls: [\"{}\"], look: \"desktop\"}}",
                                    without_login(f.url))
                      : std::format("headless Chrome could not read it: {}", r.error());
                status = r && r->status >= 400 ? r->status : status;
                if (visible == 0) {
                    content = std::format(
                        "(no text: the page builds itself with JavaScript, and {})", failed);
                } else { // what little it has is kept, and saved: the fallback's failure is a note
                    note += std::format("{}the page may build itself with JavaScript, and {}",
                                        note.empty() ? "" : "; ",
                                        failed);
                }
            }
        }
    } else if (!req.raw && looks_binary(body)) {
        auto bin = save(req.dir, id + ".bin", f.body);
        content = bin ? std::format("[binary content, {} bytes, {}] saved: {}",
                                    f.body.size(),
                                    f.content_type.empty() ? "unknown type" : f.content_type,
                                    bin->string())
                      : std::format("[binary content, {} bytes; saving failed: {}]",
                                    f.body.size(),
                                    bin.error());
        co_return Item{.text = std::format("## {}\nstatus: {}\n{}", f.final_url, f.status, content),
                       .ok = f.status < 400 && bin.has_value()};
    } else {
        content = std::move(body);
        ext = type.starts_with("text/markdown") ? "md" : "txt";
    }
    auto saved = save(req.dir, std::format("{}.{}", id, ext), content);
    const auto saved_note = saved ? saved->string() : std::format("not saved: {}", saved.error());
    bool delivered = true;
    if (!req.question.empty()) {
        // The page never enters the main context on a question: without an answer the agent
        // gets the saved path, and reads the page only if it decides to.
        if (req.summarizer == nullptr) {
            delivered = saved.has_value();
            content = std::format(
                "(question not answered: no summarizer configured; the page is at {})", saved_note);
        } else if (auto answer = co_await req.summarizer->answer(req.question, content); answer) {
            content = std::move(*answer);
        } else {
            delivered = saved.has_value();
            content = std::format(
                "(question not answered: {}; the page is at {})", answer.error(), saved_note);
        }
    }
    std::string head = std::format("## {}\nstatus: {}", where, status);
    if (!via.empty()) {
        head += std::format("\nread by: {}", via);
    }
    if (f.age) {
        head += std::format("\ncached: {} min ago",
                            std::chrono::duration_cast<std::chrono::minutes>(*f.age).count());
    }
    if (!title.empty()) {
        head += std::format("\ntitle: {}", title);
    }
    if (!note.empty()) {
        head += std::format("\nnote: {}", note);
    }
    head += std::format("\nsaved: {}", saved_note);
    // Neither an answer nor a file: the page reached no one.
    co_return Item{.text = std::move(head),
                   .ok = status < 400 && delivered,
                   .page = std::move(content),
                   .file = saved && req.question.empty() ? *saved : std::filesystem::path{}};
}

} // namespace

asio::awaitable<ToolResult>
run_fetch(std::shared_ptr<FetchState> state, const Args& args, Ctx& ctx) {
    if (ctx.services.http == nullptr) {
        co_return fail("web: no HTTP client in this session");
    }
    const auto& limits = state->limits();
    auto chrome = std::make_shared<Chrome>(
        limits.browser,
        ctx.scratch_dir / "web" /
            std::format("chrome-{:016x}", hash_bytes(ctx.call_id + ctx.session_id)),
        SpawnHooks{.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit},
        ctx.services.secret_env,
        ctx.services.known());
    const Request req{.state = std::move(state),
                      .chrome = chrome,
                      .http = ctx.services.http,
                      .summarizer = ctx.services.summarizer,
                      .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit},
                      .secret_env = ctx.services.secret_env,
                      .known = ctx.services.known(),
                      .picture = std::make_shared<FirstPicture>(),
                      .pool = ctx.services.blocking,
                      .dir = ctx.scratch_dir / "web",
                      .raw = args.contains("raw") && args.at("raw").as_bool(),
                      .question = args.contains("question")
                                      ? std::string(args.at("question").as_string())
                                      : std::string()};
    const auto ex = co_await asio::this_coro::executor;
    using Op = decltype(asio::co_spawn(ex, fetch_one(req, std::string(), 0), asio::deferred));
    std::vector<Op> ops;
    for (const auto& u : args.at("urls").as_array()) {
        ops.push_back(asio::co_spawn(
            ex, fetch_one(req, std::string(u.as_string()), ops.size()), asio::deferred));
    }
    auto awaited = co_await asio::experimental::make_parallel_group(std::move(ops))
                       .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
    auto& [order, errors, items] = awaited;
    co_await chrome->close(); // on an exception instead, its destructor kills the tree
    for (const auto& e : errors) {
        if (e) {
            std::rethrow_exception(e); // cancellation (or a bug) surfaces to the executor
        }
    }
    // All of it within what one result may show: past that the executor keeps only its two ends.
    constexpr std::size_t kHead = 1024; // a page's head, and the note of what it leaves out
    const auto cap = result_cap_bytes(ctx.context_window);
    const auto names = std::min(3UZ * kHead, cap / 4 / items.size());
    const auto room = (kHead + names) * items.size();
    const auto part = shares(items, cap - std::min(cap / 2 + kHead * items.size(), room));
    std::string out;
    bool any_ok = false;
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto& item = items[i];
        out += out.empty() ? "" : "\n\n";
        out += item.text;
        if (!item.page.empty()) {
            out += "\n\n" + shown_part(item.page, part[i], names, item.file, ctx.services.known());
        }
        any_ok = any_ok || item.ok;
    }
    auto result = any_ok ? ok(std::move(out)) : fail(std::move(out));
    result.image = req.picture->take();
    co_return result;
}

bool looks_blocked(int status, std::string_view content_type, std::string_view body) {
    static constexpr std::array<std::string_view, 9> kMarkers{
        "cf-chl",
        "just a moment",
        "attention required",
        "enable javascript",
        "javascript is required",
        "captcha",
        "checking your browser",
        "access denied",
        "please turn javascript on",
    };
    // On a 200 only a challenge shell's own wording counts: "captcha" or "access denied" in a
    // short page is as likely its content (release notes, docs).
    static constexpr std::array<std::string_view, 6> kShellMarkers{
        "cf-chl",
        "just a moment",
        "enable javascript",
        "javascript is required",
        "checking your browser",
        "please turn javascript on",
    };
    const auto low = lower(body.substr(0, 64UZ * 1024));
    const auto any_of = [&low](const auto& markers) {
        return std::ranges::any_of(
            markers, [&low](std::string_view m) { return low.find(m) != std::string::npos; });
    };
    if (!looks_html(content_type, body)) {
        return false; // an API's own refusal: its words are the answer
    }
    if (status == 403 || status == 429 || status == 503) {
        return any_of(kMarkers);
    }
    // A 200 that is only a "turn on JavaScript" shell.
    return status < 300 && body.size() < kTinyBody && any_of(kShellMarkers);
}

bool private_host(std::string_view host) {
    if (host.size() > 2 && host.front() == '[' && host.back() == ']') {
        host = host.substr(1, host.size() - 2);
    }
    boost::system::error_code ec;
    auto address = asio::ip::make_address(host, ec);
    if (!ec) {
        if (address.is_v6() && address.to_v6().is_v4_mapped()) {
            address = asio::ip::make_address_v4(asio::ip::v4_mapped, address.to_v6());
        }
        if (address.is_loopback() || address.is_unspecified()) {
            return true;
        }
        if (address.is_v4()) {
            const auto b = address.to_v4().to_bytes();
            return b[0] == 10 || (b[0] == 172 && (b[1] & 0xF0U) == 16) ||
                   (b[0] == 192 && b[1] == 168) || (b[0] == 169 && b[1] == 254) ||
                   (b[0] == 100 && (b[1] & 0xC0U) == 64); // carrier-grade NAT (Tailscale)
        }
        const auto v6 = address.to_v6();
        return v6.is_link_local() || (v6.to_bytes()[0] & 0xFEU) == 0xFC; // fc00::/7
    }
    const auto name = lower(host);
    return name == "localhost" || name.find('.') == std::string::npos ||
           std::ranges::any_of(
               std::array<std::string_view, 5>{
                   ".localhost", ".local", ".internal", ".lan", ".home.arpa"},
               [&name](std::string_view tld) { return name.ends_with(tld); });
}

std::string full_url(std::string_view typed) {
    typed.remove_prefix(std::min(typed.find_first_not_of(" \t\r\n\f"), typed.size()));
    // A scheme is letters: `example.com/?next=https://b.example` has none yet.
    const auto scheme = typed.find("://");
    if (scheme != std::string_view::npos && typed.find_first_of("/?#.") > scheme) {
        return encode_url(typed);
    }
    // An IPv6 address stands in brackets, and holds colons of its own; a login stands in front.
    auto host = typed.substr(0, typed.find_first_of("/?#"));
    host.remove_prefix(host.rfind('@') + 1); // none: npos + 1 is 0
    host = host.substr(0, host.starts_with('[') ? host.find(']') + 1 : host.find(':'));
    return encode_url(std::format("{}{}", private_host(host) ? "http://" : "https://", typed));
}

std::shared_ptr<Semaphore> FetchState::host_slots(const std::string& host) {
    const std::scoped_lock lock(mutex_);
    auto& slot = hosts_[host];
    if (!slot) {
        slot = std::make_shared<Semaphore>(limits_.per_host);
    }
    auto out = slot;
    if (hosts_.size() > kMaxHosts) {
        std::erase_if(hosts_, [this](const auto& kv) {
            return kv.second.use_count() == 1 && kv.second->available() == limits_.per_host;
        });
    }
    return out;
}

std::size_t FetchState::cached() const {
    const std::scoped_lock lock(mutex_);
    return static_cast<std::size_t>(
        std::ranges::count_if(flights_, [](const auto& kv) { return kv.second->done; }));
}

void FetchState::finish(const std::string& key,
                        const std::shared_ptr<Flight>& flight,
                        std::expected<Fetched, std::string> result) {
    {
        const std::scoped_lock lock(mutex_);
        flight->result = std::move(result);
        flight->done = true;
        flight->at = std::chrono::steady_clock::now();
        // Errors, HTTP errors (a 429 must not stick for 15 minutes), challenge pages and what may
        // be half a page are not cached; the waiters of this flight still get the result.
        const auto& r = flight->result;
        // A local server's page changes with every build, whether asked for or redirected to.
        const auto local = [](const std::string& u) {
            const auto parts = split_url(u);
            return parts && private_host(parts->host);
        };
        if (!r || r->status >= 400 || looks_blocked(r->status, lower(r->content_type), r->body) ||
            r->maybe_cut || local(r->url) || local(r->final_url)) {
            if (auto it = flights_.find(key); it != flights_.end() && it->second == flight) {
                flights_.erase(it);
            }
        }
        const auto now = std::chrono::steady_clock::now();
        std::erase_if(flights_, [&](const auto& kv) {
            return kv.second->done && now - kv.second->at > limits_.ttl;
        });
        const auto held = [this] {
            std::size_t bytes = 0;
            for (const auto& [u, f] : flights_) {
                bytes += f->done && f->result ? f->result->body.size() : 0;
            }
            return bytes;
        };
        while (flights_.size() > limits_.max_cached || held() > limits_.max_cached_bytes) {
            auto oldest = flights_.end();
            for (auto it = flights_.begin(); it != flights_.end(); ++it) {
                if (it->second->done &&
                    (oldest == flights_.end() || it->second->at < oldest->second->at)) {
                    oldest = it;
                }
            }
            if (oldest == flights_.end()) {
                break;
            }
            flights_.erase(oldest);
        }
    }
    flight->gate.release();
}

void FetchState::abandon(const std::string& key, const std::shared_ptr<Flight>& flight) {
    {
        const std::scoped_lock lock(mutex_);
        if (auto it = flights_.find(key); it != flights_.end() && it->second == flight) {
            flights_.erase(it);
        }
        flight->abandoned = true;
        flight->done = true;
    }
    flight->gate.release();
}

asio::awaitable<std::expected<Fetched, std::string>>
FetchState::get(Http& http, std::string url, bool raw) {
    // Two places of a page are one page: the server never sees the fragment. A redirect that names
    // none keeps it, as in a browser.
    std::string fragment;
    if (const auto at = url.find('#'); at != std::string::npos) {
        fragment = encode_url(std::string_view(url).substr(at));
        url.erase(at);
    }
    auto got = co_await shared(http, std::move(url), raw);
    if (got) {
        got->url += fragment;
        got->final_url += got->final_url.contains('#') ? "" : fragment;
    }
    co_return got;
}

asio::awaitable<std::expected<Fetched, std::string>>
FetchState::shared(Http& http, std::string url, bool raw) {
    const auto key = (raw ? "raw " : "") + url; // the two may differ: a page and its Markdown
    std::shared_ptr<Flight> flight;
    for (;;) {
        bool leader = false;
        bool cached = false;
        {
            const std::scoped_lock lock(mutex_);
            const auto now = std::chrono::steady_clock::now();
            if (auto it = flights_.find(key);
                it != flights_.end() &&
                (!it->second->done || now - it->second->at <= limits_.ttl)) {
                flight = it->second;
                cached = flight->done;
            } else {
                flight = std::make_shared<Flight>();
                flights_[key] = flight;
                leader = true;
            }
        }
        if (leader) {
            break;
        }
        co_await flight->gate.acquire();
        flight->gate.release(); // pass it on to the next waiter
        const std::scoped_lock lock(mutex_);
        if (flight->abandoned) {
            continue; // its leader was cancelled: this caller fetches (or joins who does)
        }
        auto result = flight->result;
        if (cached && result) {
            result->age = std::chrono::steady_clock::now() - flight->at;
        }
        co_return result;
    }

    // The leader settles the flight on every exit. Cancelled, it abandons it: the waiters do not
    // inherit its cancellation, the next one fetches.
    struct Settle {
        FetchState& self;
        const std::string& key;
        std::shared_ptr<Flight> flight;
        bool settled = false;

        Settle(FetchState& s, const std::string& k, std::shared_ptr<Flight> f)
            : self(s), key(k), flight(std::move(f)) {}

        Settle(const Settle&) = delete;
        Settle& operator=(const Settle&) = delete;
        Settle(Settle&&) = delete;
        Settle& operator=(Settle&&) = delete;

        ~Settle() {
            if (!settled) {
                self.abandon(key, flight);
            }
        }
    } settle{*this, key, flight};

    auto result = co_await fetch(http, std::move(url), raw);
    // The client answers a cancelled request with an error, which is this caller's alone.
    if (!result && (co_await asio::this_coro::cancellation_state).cancelled() !=
                       asio::cancellation_type::none) {
        co_return result;
    }
    settle.settled = true;
    finish(key, flight, result);
    co_return result;
}

asio::awaitable<std::expected<Fetched, std::string>>
FetchState::fetch(Http& http, std::string url, bool raw) {
    Fetched out{.url = url, .final_url = encode_url(url)};
    std::string login;        // a URL named it,
    std::string login_origin; // for this server and no other
    bool refreshed = false;
    auto headers = chrome_headers();
    if (!raw) {
        // Many documentation sites answer an agent with the page's own Markdown: a fraction of its
        // HTML, and nothing lost in extraction. First in the list: some look only there.
        const auto accept = std::ranges::find(headers, "Accept", &Headers::value_type::first);
        if (accept != headers.end()) {
            accept->second.insert(0, "text/markdown,");
        }
    }
    for (;;) {
        // No request line has one: the server is told in a header.
        if (auto named = take_login(out.final_url); !named.empty()) {
            login = std::move(named);
            login_origin = origin_of(out.final_url);
        }
        out.login = origin_of(out.final_url) == login_origin ? login : std::string();
        const auto parts = split_url(out.final_url);
        if (!parts || (parts->scheme != "http" && parts->scheme != "https") ||
            parts->host.empty()) {
            co_return std::unexpected(std::format("not an http(s) URL: {}", out.final_url));
        }
        // The transport never follows: each hop comes back here, through the cookie jar.
        HttpRequest req{
            .method = "GET", .url = out.final_url, .headers = headers, .follow_redirects = false};
        if (auto cookie = jar_.header_for(out.final_url); !cookie.empty()) {
            req.headers.emplace_back("Cookie", std::move(cookie));
        }
        if (!out.login.empty()) {
            req.headers.emplace_back("Authorization", basic_auth(out.login));
        }
        std::expected<HttpResponse, std::string> resp;
        {
            auto slots = host_slots(parts->host);
            // Host slot first: a request parked behind its host never holds one of the 8.
            const auto host_permit = co_await slots->take();
            const auto permit = co_await in_flight_.take();
            resp = co_await within(http, std::move(req), limits_.page);
        }
        if (!resp) {
            co_return std::unexpected(resp.error());
        }
        jar_.store(out.final_url, resp->headers_named("set-cookie"));
        std::optional<std::string> next;
        if (is_redirect(resp->status)) {
            if (const auto loc = resp->header("location"); !loc.empty()) {
                next = loc;
            }
        } else if (!raw && !refreshed && resp->status < 300 &&
                   looks_html(lower(resp->header("content-type")), resp->body)) {
            if (auto target = meta_refresh(resp->body)) {
                refreshed = true;
                next = *target;
            }
        }
        if (!next) {
            out.status = resp->status;
            out.content_type = resp->header("content-type");
            out.body = std::move(resp->body);
            out.maybe_cut = resp->maybe_cut;
            if (out.maybe_cut && (raw || !is_page(lower(out.content_type), out.body))) {
                co_return std::unexpected(std::format(
                    "{} bytes came, then the connection closed without a word that this was all "
                    "(no TLS close_notify): it may be cut short, and was not saved",
                    out.body.size()));
            }
            co_return out;
        }
        if (++out.hops > limits_.max_redirects) {
            co_return std::unexpected(std::format(
                "more than {} redirects (last: {})", limits_.max_redirects, out.final_url));
        }
        auto resolved = resolve_url(out.final_url, *next);
        if (!resolved) {
            co_return std::unexpected(std::format("bad redirect target \"{}\" from {}",
                                                  without_login(encode_url(*next)),
                                                  out.final_url));
        }
        out.final_url = std::move(*resolved);
    }
}

} // namespace lol::tools::web
