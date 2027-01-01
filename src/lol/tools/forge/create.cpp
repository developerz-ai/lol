// pr_write create (contracts § 3b): opens a PR ready for review; a draft only when asked.

#include "lol/config/scrub.hpp"
#include "lol/guards/guards.hpp"
#include "lol/tools/builtin.hpp"
#include "lol/tools/forge/body_file.hpp"
#include "lol/tools/forge/common.hpp"
#include "lol/tools/forge/receipt.hpp"
#include "lol/tools/services.hpp"

#include <charconv>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::tools::forge {

namespace asio = boost::asio;

namespace {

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
    const auto* known = ctx.services.known();
    if (auto bad = guards::scan_public_text(opt_str(args, "title") + "\n" + opt_str(args, "body"),
                                            known)) {
        co_return fail(std::format("not posted (title is line 1, the body follows): {}", *bad));
    }
    std::vector<CheckRecord> checks;
    if (ctx.services.checks && of_project(ctx)) { // they say nothing about another repository
        checks = co_await ctx.services.checks();
    }
    const auto receipt = render_receipt(checks, known);
    const auto body =
        BodyFile::write(ctx.scratch_dir, with_receipt(opt_str(args, "body"), receipt));
    if (!body) {
        co_return fail(body.error());
    }
    std::vector<std::string> argv{
        "pr", "create", "--title", opt_str(args, "title"), "--body-file", body->path().string()};
    if (const auto base = opt_str(args, "base"); !base.empty()) {
        argv.insert(argv.end(), {"--base", base});
    }
    const bool draft = opt_bool(args, "draft");
    if (draft) {
        argv.emplace_back("--draft");
    }
    auto out = co_await run_text(*gh, std::move(argv), ctx.cwd);
    if (!out) {
        const auto& [why, said] = out.error();
        // gh prints the open PR's url on a line of its own.
        if (const auto open = pr_url(why); said.contains("already exists") && !open.empty()) {
            const auto n = number_of(open);
            co_return fail(std::format(
                "not created: this branch has an open PR, #{} {}; what you push is in it. next: pr "
                "{{action: \"wait\", pr: {}}}; to change its text: `gh pr edit {} --title '…' "
                "--body-file <file>`",
                n,
                open,
                n,
                n));
        }
        co_return fail(said.contains("must first push")
                           ? why + "\nnext: `git push -u origin HEAD`, then create it again"
                           : why);
    }
    const auto url = pr_url(*out);
    if (url.empty()) {
        co_return fail(std::format("gh pr create printed no PR url: {}",
                                   config::first_bytes(*out, 200, gh->known())));
    }
    const auto n = number_of(url);
    if (n != 0 && of_project(ctx)) {
        gh->state().note_receipt(n, receipt);
    }
    co_return ok(std::format(
        "created PR #{} {}{}\nnext: pr {{action: \"wait\"}} wakes you when checks finish",
        n == 0 ? std::string("?") : std::to_string(n),
        url,
        draft ? " (draft)" : ""));
}

} // namespace lol::tools::forge
