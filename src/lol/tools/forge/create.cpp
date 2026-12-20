// pr_write create (contracts § 3b): opens a PR ready for review; a draft only when asked.

#include "lol/guards/guards.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/fs.hpp"
#include "lol/tools/services.hpp"

#include <unistd.h>

#include <atomic>
#include <charconv>
#include <format>
#include <system_error>
#include <utility>

namespace lol::tools::forge {

namespace asio = boost::asio;

namespace {

// The --body-file; removed on every exit path.
class TempBody {
public:
    explicit TempBody(std::filesystem::path p) : path_(std::move(p)) {}

    TempBody(const TempBody&) = delete;
    TempBody& operator=(const TempBody&) = delete;
    TempBody(TempBody&&) = delete;
    TempBody& operator=(TempBody&&) = delete;

    ~TempBody() {
        std::error_code ec; // our own temp file; a failed unlink changes nothing for the PR
        std::filesystem::remove(path_, ec);
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

std::string pr_url(std::string_view out) {
    std::string_view found;
    while (!out.empty()) {
        const auto nl = out.find('\n');
        const auto line = out.substr(0, nl);
        if (line.starts_with("https://") || line.starts_with("http://")) {
            found = line;
        }
        out = nl == std::string_view::npos ? std::string_view{} : out.substr(nl + 1);
    }
    return std::string(found);
}

std::int64_t number_of(std::string_view url) {
    const auto pos = url.rfind("/pull/");
    if (pos == std::string_view::npos) {
        return 0;
    }
    std::int64_t n = 0;
    const auto digits = url.substr(pos + 6);
    (void)std::from_chars(digits.data(), digits.data() + digits.size(), n); // 0 = unknown, said so
    return n;
}

} // namespace

asio::awaitable<ToolResult> pr_create_action(const Args& args, Ctx& ctx) {
    auto* gh = ctx.services.gh;
    // Nothing is posted until title and body pass the public-text scan: a PR is public forever.
    const auto* known = ctx.services.scrubber ? ctx.services.scrubber() : nullptr;
    if (auto bad = guards::scan_public_text(opt_str(args, "title") + "\n" + opt_str(args, "body"),
                                            known)) {
        co_return fail(std::format("not posted (title is line 1, the body follows): {}", *bad));
    }
    const auto dir = ctx.scratch_dir / "gh";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        co_return fail(std::format("{}: {}", dir.string(), ec.message()));
    }
    // Never named by the call id: some providers number ids per answer, and subagents share the
    // scratch dir, so two calls could write one file and post each other's text.
    static std::atomic<unsigned> seq{0};
    const TempBody body(dir / std::format("pr-body-{}-{}.md", ::getpid(), ++seq));
    if (auto w = write_private(body.path(), opt_str(args, "body")); !w) {
        co_return fail(w.error());
    }
    std::vector<std::string> argv{
        "pr", "create", "--title", opt_str(args, "title"), "--body-file", body.path().string()};
    if (const auto base = opt_str(args, "base"); !base.empty()) {
        argv.insert(argv.end(), {"--base", base});
    }
    const bool draft = opt_bool(args, "draft");
    if (draft) {
        argv.emplace_back("--draft");
    }
    auto out = co_await run_text(*gh, std::move(argv), ctx.cwd);
    if (!out) {
        co_return fail(out.error());
    }
    const auto url = pr_url(*out);
    if (url.empty()) {
        co_return fail(std::format("gh pr create printed no PR url: {}", out->substr(0, 200)));
    }
    const auto n = number_of(url);
    co_return ok(std::format(
        "created PR #{} {}{}\nnext: pr {{action: \"wait\"}} wakes you when checks finish",
        n == 0 ? std::string("?") : std::to_string(n),
        url,
        draft ? " (draft)" : ""));
}

} // namespace lol::tools::forge
