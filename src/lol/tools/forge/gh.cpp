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

bool ForgeState::claim_rerun(std::int64_t run) {
    const std::scoped_lock lock(mutex_);
    return reran_.insert(run).second;
}

void ForgeState::release_rerun(std::int64_t run) {
    const std::scoped_lock lock(mutex_);
    reran_.erase(run);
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

asio::awaitable<std::expected<std::string, std::string>>
run_text(GhRunner& gh, std::vector<std::string> args, const std::filesystem::path& cwd) {
    const auto label = describe(args);
    auto r = co_await gh.run(std::move(args), {}, cwd);
    if (!r) {
        co_return std::unexpected(std::format("{}: {}", label, r.error()));
    }
    if (r->exit_code != 0) {
        auto why = trimmed(tail(r->err.empty() ? r->out : r->err, 600));
        co_return std::unexpected(std::format("{}: exit {}: {}", label, r->exit_code, why));
    }
    co_return std::move(r->out);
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
