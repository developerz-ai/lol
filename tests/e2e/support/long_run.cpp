#include "long_run.hpp"

#include <cstdlib>
#include <format>
#include <fstream>
#include <string>

namespace lol::e2e {

HttpResponse
sized_sse(std::span<const Block> blocks, std::string_view model, std::size_t request_bytes) {
    auto body = anthropic_sse(blocks, model);
    constexpr std::string_view kFixed = R"("input_tokens":120)";
    if (const auto at = body.find(kFixed); request_bytes > 0 && at != std::string::npos) {
        body.replace(at, kFixed.size(), std::format(R"("input_tokens":{})", request_bytes / 4));
    }
    return HttpResponse{.status = 200, .content_type = "text/event-stream", .body = body};
}

std::filesystem::path with_fake_gh(LolWorld& world) {
    const auto bin = world.home() / "bin";
    std::filesystem::create_directories(bin);
    const auto log = world.home() / "gh.log";
    const auto count = world.home() / "gh.prs";
    std::ofstream(bin / "gh") << std::format(
        "#!/bin/sh\n"
        "echo \"$*\" >> '{0}'\n"
        "case \"$*\" in\n"
        "*graphql*) n=$(echo \"$*\" | sed -n 's/.*number=\\([0-9]*\\).*/\\1/p');"
        " sed -e \"s/\\\"number\\\": 12/\\\"number\\\": $n/\" -e \"s#pull/12#pull/$n#\""
        " '" LOL_E2E_FIXTURES "/../../fixtures/gh/status_green.json' ;;\n"
        "'pr create '*) n=$(( $(cat '{1}' 2>/dev/null || echo 0) + 1 )); echo $n > '{1}';"
        " echo https://github.com/acme/widget/pull/$n ;;\n"
        "*compare/main...*) echo 0 ;;\n"
        "'pr merge '*) ;;\n"
        "'pr view '*) echo \"{{\\\"state\\\":\\\"MERGED\\\",\\\"mergeCommit\\\":"
        "{{\\\"oid\\\":\\\"abc\\\"}},\\\"url\\\":\\\"https://github.com/acme/widget/pull/"
        "$3\\\"}}\" "
        ";;\n"
        "*) echo 'Logged in to github.com as e2e' ;;\n"
        "esac\n",
        log.string(),
        count.string());
    std::filesystem::permissions(bin / "gh", std::filesystem::perms::owner_all);
    const char* path = std::getenv("PATH"); // NOLINT(concurrency-mt-unsafe): before any thread
    world.set(std::format("PATH={}:{}", bin.string(), path != nullptr ? path : "/usr/bin:/bin"));
    return log;
}

} // namespace lol::e2e
