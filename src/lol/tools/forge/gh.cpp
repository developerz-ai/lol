#include "lol/tools/forge/gh.hpp"

#include "lol/tools/fs.hpp"
#include "lol/tools/process.hpp"

#include <unistd.h>

#include <boost/json/parse.hpp>

#include <algorithm>
#include <format>
#include <system_error>
#include <utility>

namespace lol::tools::forge {

namespace asio = boost::asio;
namespace json = boost::json;

namespace {

constexpr std::size_t kMaxOut = 32UZ * 1024 * 1024;
constexpr std::size_t kExcerpt = 200;

std::string tail(std::string_view s, std::size_t n) {
    return std::string(s.size() > n ? s.substr(s.size() - n) : s);
}

std::string trimmed(std::string_view s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
        s.remove_suffix(1);
    }
    while (!s.empty() && (s.front() == '\n' || s.front() == ' ')) {
        s.remove_prefix(1);
    }
    return std::string(s);
}

// The request body file for `gh api --input`; removed on every exit path.
class BodyFile {
public:
    explicit BodyFile(std::filesystem::path p) : path_(std::move(p)) {}

    BodyFile(const BodyFile&) = delete;
    BodyFile& operator=(const BodyFile&) = delete;
    BodyFile(BodyFile&&) = delete;
    BodyFile& operator=(BodyFile&&) = delete;

    ~BodyFile() {
        std::error_code ec; // nothing to do about a failed unlink of our own temp file
        std::filesystem::remove(path_, ec);
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

} // namespace

ForgeState::~ForgeState() {
    stop_waits();
}

std::chrono::system_clock::time_point ForgeState::first_seen(std::int64_t pr,
                                                             const std::string& sha) {
    const auto t = now(); // outside the lock: an injected clock may do anything
    const std::scoped_lock lock(mutex_);
    return seen_.try_emplace(std::pair{pr, sha}, t).first->second;
}

bool ForgeState::claim_rerun(std::int64_t run, std::string jobs, std::set<std::int64_t> ids) {
    const std::scoped_lock lock(mutex_);
    return reran_
        .try_emplace(run, Rerun{.at = now(), .jobs = std::move(jobs), .ids = std::move(ids)})
        .second;
}

std::optional<ForgeState::Rerun> ForgeState::rerun_of(std::int64_t run) const {
    const std::scoped_lock lock(mutex_);
    const auto it = reran_.find(run);
    return it == reran_.end() ? std::nullopt : std::optional{it->second};
}

void ForgeState::release_rerun(std::int64_t run) {
    const std::scoped_lock lock(mutex_);
    reran_.erase(run);
}

void ForgeState::note_judged(std::int64_t job, Blame blame) {
    const std::scoped_lock lock(mutex_);
    judged_.emplace(job, blame);
}

std::optional<Blame> ForgeState::judged(std::int64_t job) const {
    const std::scoped_lock lock(mutex_);
    const auto it = judged_.find(job);
    return it == judged_.end() ? std::nullopt : std::optional{it->second};
}

void ForgeState::note_absent(std::int64_t pr, const std::string& bot, bool absent) {
    const std::scoped_lock lock(mutex_);
    if (absent) {
        absent_.emplace(pr, bot);
    } else {
        absent_.erase({pr, bot});
    }
}

bool ForgeState::was_absent(std::int64_t pr, const std::string& bot) const {
    const std::scoped_lock lock(mutex_);
    return absent_.contains({pr, bot});
}

std::shared_ptr<WaitHandle> ForgeState::add_wait(std::string id) {
    auto h = std::make_shared<WaitHandle>();
    h->id = std::move(id);
    const std::scoped_lock lock(mutex_);
    std::erase_if(waits_, [](const auto& w) { return w->done.load(); });
    waits_.push_back(h);
    return h;
}

std::size_t ForgeState::live_waits() const {
    const std::scoped_lock lock(mutex_);
    return static_cast<std::size_t>(
        std::ranges::count_if(waits_, [](const auto& w) { return !w->done.load(); }));
}

void ForgeState::stop_waits() noexcept {
    const std::scoped_lock lock(mutex_);
    for (const auto& w : waits_) {
        w->stop = true;
    }
}

ProcessGhRunner::ProcessGhRunner(std::filesystem::path scratch_dir,
                                 std::chrono::milliseconds deadline,
                                 SpawnHooks hooks)
    : scratch_dir_(std::move(scratch_dir)), deadline_(deadline), hooks_(std::move(hooks)) {
}

ProcessGhRunner::~ProcessGhRunner() {
    state().stop_waits(); // before this object is gone, not after (base dtor runs later)
}

asio::awaitable<std::expected<GhOutput, std::string>> ProcessGhRunner::run(
    std::vector<std::string> args, std::string_view stdin_data, const std::filesystem::path& cwd) {
    static std::atomic<unsigned> seq{0};
    std::optional<BodyFile> body;
    if (!stdin_data.empty()) {
        const auto dir = scratch_dir_ / "gh";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (ec) {
            co_return std::unexpected(std::format("{}: {}", dir.string(), ec.message()));
        }
        body.emplace(dir / std::format("body-{}-{}.json", ::getpid(), ++seq));
        if (auto w = write_private(body->path(), stdin_data); !w) {
            co_return std::unexpected(w.error());
        }
        args.emplace_back("--input");
        args.push_back(body->path().string());
    }
    const auto label = describe(args);
    SpawnSpec spec{.argv = {"gh"}, .cwd = cwd, .env = child_environment({}), .hooks = hooks_};
    spec.argv.insert(spec.argv.end(), args.begin(), args.end());
    auto r = co_await run_command(std::move(spec), kMaxOut, deadline_);
    if (!r) {
        co_return std::unexpected(r.error());
    }
    if (r->truncated) {
        // A prefix passed off as the whole (a job log, a JSON page) misleads: say it was cut.
        co_return std::unexpected(
            std::format("{}: output passed {} MiB and was cut; open it with gh directly",
                        label,
                        kMaxOut >> 20));
    }
    co_return GhOutput{
        .exit_code = r->exit_code, .out = std::move(r->out), .err = std::move(r->err)};
}

std::string describe(const std::vector<std::string>& args) {
    std::string out = "gh";
    std::size_t words = 0;
    for (const auto& a : args) {
        if (words++ == 3 || a.size() > 40 || a.find('\n') != std::string::npos) {
            break;
        }
        out += ' ';
        out += a;
    }
    return out;
}

namespace {

std::expected<std::string, std::string> text_of(std::string_view label,
                                                std::expected<GhOutput, std::string> r) {
    if (!r) {
        return std::unexpected(std::format("{}: {}", label, r.error()));
    }
    if (r->exit_code != 0) {
        auto why = trimmed(tail(r->err.empty() ? r->out : r->err, 600));
        return std::unexpected(std::format("{}: exit {}: {}", label, r->exit_code, why));
    }
    return std::move(r->out);
}

bool in_range(char c, unsigned char from, unsigned char to) {
    const auto u = static_cast<unsigned char>(c);
    return u >= from && u <= to;
}

// How many bytes the UTF-8 character at `at` has; 0 when it is none.
std::size_t character_length(std::string_view s, std::size_t at) {
    const char lead = s[at];
    const std::size_t length = in_range(lead, 0, 0x7f)      ? 1
                               : in_range(lead, 0xc2, 0xdf) ? 2
                               : in_range(lead, 0xe0, 0xef) ? 3
                               : in_range(lead, 0xf0, 0xf4) ? 4
                                                            : 0;
    const auto rest = s.substr(at).substr(0, length);
    // Written longer than needed, a surrogate, or past the last character: the second byte tells.
    if (rest.size() > 1 && ((lead == '\xe0' && in_range(rest[1], 0x80, 0x9f)) ||
                            (lead == '\xed' && in_range(rest[1], 0xa0, 0xbf)) ||
                            (lead == '\xf0' && in_range(rest[1], 0x80, 0x8f)) ||
                            (lead == '\xf4' && in_range(rest[1], 0x90, 0xbf)))) {
        return 0;
    }
    return rest.size() == length &&
                   std::ranges::all_of(rest.substr(std::min<std::size_t>(1, length)),
                                       [](char c) { return in_range(c, 0x80, 0xbf); })
               ? length
               : 0;
}

// A control character past ASCII, as UTF-8 writes it: U+0080 to U+009F.
bool is_c1(std::string_view s, std::size_t at) {
    return s[at] == '\xc2' && at + 1 < s.size() && in_range(s[at + 1], 0x80, 0x9f);
}

// The length of the escape sequence at `at`, which is ESC or an 8-bit form of `ESC x`.
std::size_t escape_length(std::string_view s, std::size_t at) {
    if (at + 1 == s.size()) {
        return 1;
    }
    const char kind = s[at] == '\x1b' ? s[at + 1] : static_cast<char>(s[at + 1] - 0x40);
    auto end = at + 2;
    const auto skip = [&](unsigned char from, unsigned char to) {
        while (end < s.size() && in_range(s[end], from, to)) {
            ++end;
        }
    };
    if (kind == '[') { // colours, cursor: parameters, then one final byte
        skip(0x20, 0x3f);
        return end - at + (end < s.size() && in_range(s[end], 0x40, 0x7e) ? 1 : 0);
    }
    if (std::string_view{"]PX^_"}.contains(kind)) { // a title, link or clipboard up to its end
        for (; end < s.size() && s[end] != '\n' && s[end] != '\r'; ++end) {
            if (s[end] == '\a') {
                return end + 1 - at;
            }
            if (s.substr(end).starts_with("\x1b\\") || s.substr(end).starts_with("\xc2\x9c")) {
                return end + 2 - at;
            }
            if (s[end] == '\x1b') {
                break; // never closed: the next sequence begins
            }
        }
        return end - at;
    }
    if (in_range(kind, 0x20, 0x2f)) { // a character set
        skip(0x20, 0x2f);
        return end - at + (end < s.size() && in_range(s[end], 0x30, 0x7e) ? 1 : 0);
    }
    return s[at] != '\x1b' || in_range(kind, 0x30, 0x7e) ? 2 : 1;
}

} // namespace

std::string plain_text(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size();) {
        if (raw[i] == '\x1b' || is_c1(raw, i)) {
            i += escape_length(raw, i);
            continue;
        }
        const auto length = character_length(raw, i);
        const char c = raw[i];
        if (length > 1) {
            out += raw.substr(i, length);
        } else if (c == '\r') {
            out += raw.substr(i + 1).starts_with('\n') ? "" : "\n"; // a redrawn line
        } else if (c == '\n' || c == '\t' ||
                   // Not the controls, nor those of an 8-bit terminal outside any character.
                   !(in_range(c, 0, 0x1f) || in_range(c, 0x7f, 0x9f))) {
            out += c;
        }
        i += std::max<std::size_t>(length, 1);
    }
    return out;
}

asio::awaitable<std::expected<std::string, std::string>>
run_text(GhRunner& gh, std::vector<std::string> args, const std::filesystem::path& cwd) {
    const auto label = describe(args);
    auto r = co_await gh.run(std::move(args), {}, cwd);
    co_return text_of(label, std::move(r));
}

asio::awaitable<std::expected<std::string, std::string>>
run_raw(GhRunner& gh, std::string path, const std::filesystem::path& cwd) {
    // gh refuses a raw body with escape sequences since 2.97.0, and every Actions log has some.
    std::vector<std::string> args{"api", path, "--allow-escape-sequences"};
    const auto label = describe(args);
    auto r = co_await gh.run(std::move(args), {}, cwd);
    if (r && r->exit_code != 0 &&
        r->err.contains("unknown flag: --allow-escape-sequences")) { // an older gh prints it as is
        std::vector<std::string> plain{"api", std::move(path)};
        r = co_await gh.run(std::move(plain), {}, cwd);
    }
    co_return text_of(label, std::move(r)).transform([](const std::string& s) {
        return plain_text(s);
    });
}

asio::awaitable<std::expected<json::value, std::string>>
run_json(GhRunner& gh, std::vector<std::string> args, const std::filesystem::path& cwd) {
    const auto label = describe(args);
    auto r = co_await gh.run(std::move(args), {}, cwd);
    if (!r) {
        co_return std::unexpected(std::format("{}: {}", label, r.error()));
    }
    boost::system::error_code ec;
    auto v = json::parse(r->out, ec);
    if (r->exit_code != 0) {
        // GraphQL errors still print the response; keep data when there is some.
        if (!ec && v.is_object() && v.as_object().contains("data") &&
            !v.as_object().at("data").is_null()) {
            co_return v;
        }
        auto why = trimmed(tail(r->err.empty() ? r->out : r->err, 600));
        co_return std::unexpected(std::format("{}: exit {}: {}", label, r->exit_code, why));
    }
    if (ec) {
        co_return std::unexpected(
            std::format("{}: expected JSON, got: {}",
                        label,
                        trimmed(std::string_view(r->out).substr(0, kExcerpt))));
    }
    co_return v;
}

asio::awaitable<std::expected<std::int64_t, std::string>>
resolve_pr(GhRunner& gh, std::optional<std::int64_t> pr, const std::filesystem::path& cwd) {
    if (pr) {
        co_return *pr;
    }
    auto v = co_await run_json(gh, {"pr", "view", "--json", "number"}, cwd);
    if (!v) {
        co_return std::unexpected(
            std::format("no PR for the current branch ({}); pass pr", v.error()));
    }
    const auto* n = at(*v, {"number"});
    if (n == nullptr || !n->is_int64()) {
        co_return std::unexpected(std::string("gh pr view: no number in the response; pass pr"));
    }
    co_return n->as_int64();
}

const json::value* at(const json::value& v, std::initializer_list<std::string_view> path) {
    const json::value* cur = &v;
    for (const auto key : path) {
        if (!cur->is_object()) {
            return nullptr;
        }
        cur = cur->as_object().if_contains(key);
        if (cur == nullptr) {
            return nullptr;
        }
    }
    return cur;
}

std::string str_at(const json::value& v, std::initializer_list<std::string_view> path) {
    const auto* p = at(v, path);
    return p != nullptr && p->is_string() ? std::string(p->as_string()) : std::string();
}

} // namespace lol::tools::forge
