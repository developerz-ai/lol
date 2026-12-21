#include "lol/tools/forge/receipt.hpp"

#include "lol/guards/guards.hpp"
#include "lol/tools/forge/body_file.hpp"

#include <algorithm>
#include <chrono>
#include <format>
#include <utility>
#include <vector>

namespace lol::tools::forge {

namespace asio = boost::asio;

namespace {

constexpr std::string_view kBegin = "<!-- lol:checks -->";
constexpr std::string_view kEnd = "<!-- /lol:checks -->";
constexpr std::size_t kCommandMax = 120;

std::string took(std::chrono::milliseconds t) {
    const auto s = (t.count() + 999) / 1000;
    return s < 60 ? std::format("{}s", s) : std::format("{}m{:02}s", s / 60, s % 60);
}

// A command as one cell of a table: one line, in a code span its own backticks cannot end.
std::string cell(std::string_view command) {
    std::string text;
    for (const char c : command.substr(0, command.find('\n'))) {
        if (c == '|') {
            text += '\\'; // a bar ends the cell, also inside a code span
        }
        text += c;
    }
    if (text.size() > kCommandMax) {
        auto end = kCommandMax;
        while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U) {
            --end; // not inside a UTF-8 character
        }
        end -= end > 0 && text[end - 1] == '\\' ? 1U : 0U;
        text = text.substr(0, end) + "…";
    } else if (command.contains('\n')) {
        text += " …";
    }
    const std::string_view tick = text.contains('`') ? "``" : "`";
    const std::string_view pad = text.contains('`') ? " " : "";
    return std::format("{}{}{}{}{}", tick, pad, text, pad, tick);
}

} // namespace

std::string render_receipt(std::span<const CheckRecord> checks, const config::Scrubber* known) {
    if (checks.empty()) {
        return {};
    }
    std::string rows;
    std::size_t failed = 0;
    std::size_t stale = 0;
    for (std::size_t i = 0; i < checks.size(); ++i) {
        const auto& c = checks[i];
        failed += c.exit != 0 ? 1U : 0U;
        stale += c.stale ? 1U : 0U;
        if (i >= kReceiptRows) {
            continue;
        }
        const bool secret = guards::scan_public_text(c.command, known).has_value();
        rows += std::format("\n| {} | {}{} | {} |",
                            secret ? "(not shown: it names something private)" : cell(c.command),
                            c.exit == 0 ? std::string("passed")
                                        : std::format("**failed** (exit {})", c.exit),
                            c.stale ? ", stale: files changed after it" : "",
                            took(c.took));
    }
    std::string sum = std::format("{} passed", checks.size() - failed);
    if (failed > 0) {
        sum += std::format(", {} failed", failed);
    }
    if (stale > 0) {
        sum += std::format(", {} stale", stale);
    }
    if (checks.size() > kReceiptRows) {
        rows += std::format("\n\n… and {} more", checks.size() - kReceiptRows);
    }
    return std::format("{}\n<details><summary>Checks lol ran: {}</summary>\n\n| Check | Result | "
                       "Took |\n|---|---|---|{}\n\nRecorded by lol when each command ended.\n"
                       "</details>\n{}",
                       kBegin,
                       sum,
                       rows,
                       kEnd);
}

std::string with_receipt(std::string_view body, std::string_view receipt) {
    const auto from = body.rfind(kBegin);
    const auto end =
        from == std::string_view::npos ? std::string_view::npos : body.find(kEnd, from);
    if (end != std::string_view::npos) {
        auto before = body.substr(0, from);
        const auto after = body.substr(end + kEnd.size());
        if (receipt.empty()) {
            before = before.substr(0, before.find_last_not_of('\n') + 1);
        }
        return std::format("{}{}{}", before, receipt, after);
    }
    if (receipt.empty()) {
        return std::string(body);
    }
    const auto gap = body.empty()             ? std::string_view()
                     : body.ends_with("\n\n") ? std::string_view()
                     : body.ends_with('\n')   ? std::string_view("\n")
                                              : std::string_view("\n\n");
    return std::format("{}{}{}\n", body, gap, receipt);
}

asio::awaitable<std::string> refresh_receipt(GhRunner& gh, std::int64_t pr, const Ctx& ctx) {
    if (!ctx.services.checks) {
        co_return std::string();
    }
    const auto receipt = render_receipt(ctx.services.checks(),
                                        ctx.services.scrubber ? ctx.services.scrubber() : nullptr);
    if (receipt.empty() || gh.state().receipt(pr) == receipt) {
        co_return std::string(); // nothing recorded, or nothing new
    }
    const auto not_updated = [](std::string_view why) {
        return std::format("\nthe checks in the PR's body were not updated: {}", why);
    };
    auto v = co_await run_json(
        gh,
        pr_query("query($owner: String!, $name: String!, $number: Int!) { repository(owner: "
                 "$owner, name: $name) { pullRequest(number: $number) { viewerDidAuthor body } } }",
                 pr),
        ctx.cwd);
    if (!v) {
        co_return not_updated(v.error());
    }
    const auto* node = at(*v, {"data", "repository", "pullRequest"});
    const auto* own = node == nullptr ? nullptr : at(*node, {"viewerDidAuthor"});
    const auto* text = node == nullptr ? nullptr : at(*node, {"body"});
    if (own == nullptr || !own->is_bool() || text == nullptr || !text->is_string()) {
        co_return not_updated("GitHub's answer has no body");
    }
    if (!own->as_bool()) {
        co_return std::string(); // somebody else's words
    }
    const auto body = std::string(text->as_string());
    const auto updated = with_receipt(body, receipt);
    if (updated != body) {
        const auto file = BodyFile::write(ctx.scratch_dir, updated);
        if (!file) {
            co_return not_updated(file.error());
        }
        std::vector<std::string> argv{
            "pr", "edit", std::to_string(pr), "--body-file", file->path().string()};
        if (auto edited = co_await run_text(gh, std::move(argv), ctx.cwd); !edited) {
            co_return not_updated(edited.error());
        }
    }
    gh.state().note_receipt(pr, receipt);
    co_return std::string();
}

} // namespace lol::tools::forge
