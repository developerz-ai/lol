// fetch (contracts § 3 + § 3a): many URLs in parallel, a real browser's headers and cookies, main
// content as markdown, the full text saved under tmp/lol/web/, an optional `question` pass.

#include "lol/tools/web/fetch.hpp"

#include "lol/tools/builtin.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/process.hpp"
#include "lol/tools/services.hpp"
#include "lol/tools/state.hpp"
#include "lol/tools/web/chrome.hpp"
#include "lol/tools/web/html.hpp"
#include "lol/tools/web/summarizer.hpp"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/experimental/parallel_group.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <exception>
#include <format>
#include <system_error>
#include <utility>

namespace lol::tools::web {

namespace asio = boost::asio;
namespace json = boost::json;

namespace {

constexpr std::size_t kMaxHosts = 256;
constexpr std::size_t kShownBytes = 100UZ * 1024;
constexpr std::size_t kTinyBody = 2048;
constexpr std::chrono::milliseconds kPdfDeadline{60'000};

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

void pretty(const json::value& v, std::string& out, int depth) {
    const auto pad = [&out](int d) { out.append(static_cast<std::size_t>(d) * 2, ' '); };
    if (v.is_object()) {
        const auto& o = v.get_object();
        if (o.empty()) {
            out += "{}";
            return;
        }
        out += "{\n";
        std::size_t i = 0;
        for (const auto& [k, x] : o) {
            pad(depth + 1);
            out += json::serialize(json::string(k));
            out += ": ";
            pretty(x, out, depth + 1);
            out += ++i < o.size() ? ",\n" : "\n";
        }
        pad(depth);
        out += '}';
    } else if (v.is_array()) {
        const auto& a = v.get_array();
        if (a.empty()) {
            out += "[]";
            return;
        }
        out += "[\n";
        std::size_t i = 0;
        for (const auto& x : a) {
            pad(depth + 1);
            pretty(x, out, depth + 1);
            out += ++i < a.size() ? ",\n" : "\n";
        }
        pad(depth);
        out += ']';
    } else {
        out += json::serialize(v);
    }
}

// Does the document hold a number that is not an exact integer? Re-serializing one rewrites it
// (1.10 → 1.1E0, an id past 2^64 loses digits), so such a body is shown as sent.
bool has_double(const json::value& v) {
    if (v.is_double()) {
        return true;
    }
    if (v.is_object()) {
        return std::ranges::any_of(v.get_object(),
                                   [](const auto& kv) { return has_double(kv.value()); });
    }
    if (v.is_array()) {
        return std::ranges::any_of(v.get_array(), [](const auto& x) { return has_double(x); });
    }
    return false;
}

std::optional<std::string> pretty_json(std::string_view body) {
    boost::system::error_code ec;
    const auto v = json::parse(body, ec);
    if (ec || has_double(v)) {
        return std::nullopt;
    }
    std::string out;
    pretty(v, out, 0);
    return out;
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
    if (auto w = write_atomic(path, content); !w) {
        return std::unexpected(w.error());
    }
    return path;
}

struct Item {
    std::string text;
    bool ok = false;
};

struct Request {
    std::shared_ptr<FetchState> state;
    Http* http = nullptr;
    Summarizer* summarizer = nullptr;
    SpawnHooks hooks;
    std::filesystem::path dir; // <scratch>/web
    bool raw = false;
    std::string question;
};

asio::awaitable<std::string> pdf_text(const std::filesystem::path& pdf, SpawnHooks hooks) {
    if (find_program("pdftotext").empty()) {
        co_return std::format(
            "PDF saved: {} (install pdftotext to read it as text, or read the file)", pdf.string());
    }
    SpawnSpec spec{.argv = {"pdftotext", "-layout", pdf.string(), "-"},
                   .cwd = pdf.parent_path(),
                   .env = child_environment({}),
                   .hooks = std::move(hooks)};
    auto out = co_await run_command(std::move(spec), 16UZ * 1024 * 1024, kPdfDeadline);
    if (!out) {
        co_return std::format("PDF saved: {} (pdftotext failed: {})", pdf.string(), out.error());
    }
    if (out->exit_code != 0) {
        co_return std::format(
            "PDF saved: {} (pdftotext exit {}: {})", pdf.string(), out->exit_code, out->err);
    }
    co_return out->out;
}

asio::awaitable<Item> fetch_one(Request req, std::string url) {
    auto got = co_await req.state->get(*req.http, url);
    if (!got) {
        co_return Item{.text = std::format("## {}\nerror: {}", url, got.error()), .ok = false};
    }
    const auto& f = *got;
    const auto type = lower(f.content_type);
    // Two URLs can land on one final URL with different bodies: each keeps its own file.
    const auto id = hex_id(std::format("{}\n{}", f.url, f.final_url));
    if (looks_blocked(f.status, type, f.body)) {
        co_return Item{.text = std::format(
                           "## {}\nstatus: {}\nblocked: needs a real browser. Use a browser MCP "
                           "tool (playwright, browser-use, chrome-devtools) if one is "
                           "configured; lol ships no browser.",
                           f.final_url,
                           f.status),
                       .ok = false};
    }
    std::string title;
    std::string content;
    std::string ext = "md";
    const bool pdf_body =
        type.find("application/pdf") != std::string::npos || f.body.starts_with("%PDF-");
    if (req.raw && (pdf_body || looks_binary(f.body))) {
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
    }
    // raw: the body as is (the final branch); otherwise by what the body is
    if (!req.raw && pdf_body) {
        auto pdf = save(req.dir, id + ".pdf", f.body);
        if (!pdf) {
            co_return Item{
                .text = std::format("## {}\nerror: saving the PDF: {}", f.final_url, pdf.error()),
                .ok = false};
        }
        content = co_await pdf_text(*pdf, req.hooks);
        ext = "txt";
    } else if (!req.raw && type.find("json") != std::string::npos) {
        content = pretty_json(f.body).value_or(f.body);
        ext = "json";
    } else if (!req.raw && looks_html(type, f.body)) {
        auto page = extract(f.body, f.final_url);
        title = std::move(page.title);
        content = std::move(page.markdown);
    } else if (!req.raw && looks_binary(f.body)) {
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
        content = f.body;
        ext = "txt";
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
    if (content.size() > kShownBytes) {
        content.resize(kShownBytes);
        content += std::format("\n[cut at 100 KB; full text: {}]", saved_note);
    }
    std::string head = std::format("## {}\nstatus: {}", f.final_url, f.status);
    if (!title.empty()) {
        head += std::format("\ntitle: {}", title);
    }
    head += std::format("\nsaved: {}", saved_note);
    // Neither an answer nor a file: the page reached no one.
    co_return Item{.text = std::format("{}\n\n{}", head, content),
                   .ok = f.status < 400 && delivered};
}

asio::awaitable<ToolResult>
run_fetch(std::shared_ptr<FetchState> state, const Args& args, Ctx& ctx) {
    if (ctx.services.http == nullptr) {
        co_return fail("fetch: no HTTP client in this session");
    }
    const Request req{.state = std::move(state),
                      .http = ctx.services.http,
                      .summarizer = ctx.services.summarizer,
                      .hooks = {.on_spawn = ctx.services.on_spawn, .on_exit = ctx.services.on_exit},
                      .dir = ctx.scratch_dir / "web",
                      .raw = args.contains("raw") && args.at("raw").as_bool(),
                      .question = args.contains("question")
                                      ? std::string(args.at("question").as_string())
                                      : std::string()};
    const auto ex = co_await asio::this_coro::executor;
    using Op = decltype(asio::co_spawn(ex, fetch_one(req, std::string()), asio::deferred));
    std::vector<Op> ops;
    for (const auto& u : args.at("urls").as_array()) {
        ops.push_back(
            asio::co_spawn(ex, fetch_one(req, std::string(u.as_string())), asio::deferred));
    }
    auto [order, errors, items] =
        co_await asio::experimental::make_parallel_group(std::move(ops))
            .async_wait(asio::experimental::wait_for_all(), asio::use_awaitable);
    for (const auto& e : errors) {
        if (e) {
            std::rethrow_exception(e); // cancellation (or a bug) surfaces to the executor
        }
    }
    std::string out;
    bool any_ok = false;
    for (const auto& item : items) {
        out += out.empty() ? "" : "\n\n";
        out += item.text;
        any_ok = any_ok || item.ok;
    }
    co_return any_ok ? ok(std::move(out)) : fail(std::move(out));
}

} // namespace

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
    if (status == 403 || status == 429 || status == 503) {
        return any_of(kMarkers);
    }
    // A 200 that is only a "turn on JavaScript" shell: an HTML page, never JSON or text.
    return status < 300 && body.size() < kTinyBody && any_of(kShellMarkers) &&
           looks_html(content_type, body);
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

void FetchState::finish(const std::string& url,
                        const std::shared_ptr<Flight>& flight,
                        std::expected<Fetched, std::string> result) {
    {
        const std::scoped_lock lock(mutex_);
        flight->result = std::move(result);
        flight->done = true;
        flight->at = std::chrono::steady_clock::now();
        // Errors, HTTP errors (a 429 must not stick for 15 minutes) and challenge pages are
        // not cached; the waiters of this flight still get the result.
        const auto& r = flight->result;
        if (!r || r->status >= 400 || looks_blocked(r->status, lower(r->content_type), r->body)) {
            if (auto it = flights_.find(url); it != flights_.end() && it->second == flight) {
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

asio::awaitable<std::expected<Fetched, std::string>> FetchState::get(Http& http, std::string url) {
    std::shared_ptr<Flight> flight;
    bool leader = false;
    {
        const std::scoped_lock lock(mutex_);
        const auto now = std::chrono::steady_clock::now();
        if (auto it = flights_.find(url);
            it != flights_.end() && (!it->second->done || now - it->second->at <= limits_.ttl)) {
            flight = it->second;
        } else {
            flight = std::make_shared<Flight>();
            flights_[url] = flight;
            leader = true;
        }
    }
    if (!leader) {
        co_await flight->gate.acquire();
        flight->gate.release(); // pass it on to the next waiter
        const std::scoped_lock lock(mutex_);
        co_return flight->result;
    }

    // The leader settles the flight on every exit, cancellation included, so waiters never hang.
    struct Settle {
        FetchState& self;
        const std::string& url;
        std::shared_ptr<Flight> flight;
        bool settled = false;

        Settle(FetchState& s, const std::string& u, std::shared_ptr<Flight> f)
            : self(s), url(u), flight(std::move(f)) {}

        Settle(const Settle&) = delete;
        Settle& operator=(const Settle&) = delete;
        Settle(Settle&&) = delete;
        Settle& operator=(Settle&&) = delete;

        ~Settle() {
            if (!settled) {
                self.finish(url, flight, std::unexpected(std::string("cancelled")));
            }
        }
    } settle{*this, url, flight};

    auto result = co_await fetch(http, url);
    settle.settled = true;
    finish(url, flight, result);
    co_return result;
}

asio::awaitable<std::expected<Fetched, std::string>> FetchState::fetch(Http& http,
                                                                       std::string url) {
    Fetched out{.url = url, .final_url = url};
    bool refreshed = false;
    for (;;) {
        const auto parts = split_url(out.final_url);
        if (!parts || (parts->scheme != "http" && parts->scheme != "https") ||
            parts->host.empty()) {
            co_return std::unexpected(std::format("not an http(s) URL: {}", out.final_url));
        }
        HttpRequest req{.method = "GET", .url = out.final_url, .headers = chrome_headers()};
        if (auto cookie = jar_.header_for(out.final_url); !cookie.empty()) {
            req.headers.emplace_back("Cookie", std::move(cookie));
        }
        std::expected<HttpResponse, std::string> resp;
        {
            auto slots = host_slots(parts->host);
            // Host slot first: a request parked behind its host never holds one of the 8.
            const auto host_permit = co_await slots->take();
            const auto permit = co_await in_flight_.take();
            resp = co_await http.request(std::move(req));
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
        } else if (!refreshed && resp->status < 300 &&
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
            co_return out;
        }
        if (++out.hops > limits_.max_redirects) {
            co_return std::unexpected(std::format(
                "more than {} redirects (last: {})", limits_.max_redirects, out.final_url));
        }
        auto resolved = resolve_url(out.final_url, *next);
        if (!resolved) {
            co_return std::unexpected(
                std::format("bad redirect target \"{}\" from {}", *next, out.final_url));
        }
        out.final_url = std::move(*resolved);
    }
}

} // namespace lol::tools::web

namespace lol::tools {

Tool fetch_tool() {
    auto state = std::make_shared<web::FetchState>();
    return Tool{
        .name = "fetch",
        .description =
            "Fetch web pages in parallel (1-20 URLs) like a real browser (Chrome headers, cookies, "
            "redirects). Per URL: final url, status, title and the main content as markdown "
            "(JSON pretty-printed); 100 KB each, the full text saved under tmp/lol/web/ with its "
            "path. raw:true returns the body as is. question: a cheap model keeps only what "
            "answers it, so the raw page never enters your context. Pages that need a real "
            "browser are reported as blocked.",
        .schema = schema(R"json({
            "type": "object",
            "properties": {
                "urls": {"type": "array", "items": {"type": "string"}, "minItems": 1, "maxItems": 20, "description": "http(s) URLs, fetched in parallel"},
                "raw": {"type": "boolean", "description": "the body as is, no extraction"},
                "question": {"type": "string", "description": "keep only what answers this"}
            },
            "required": ["urls"]
        })json"),
        .run = [state](const Args& args, Ctx& ctx) { return web::run_fetch(state, args, ctx); },
    };
}

} // namespace lol::tools
