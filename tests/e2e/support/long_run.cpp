#include "long_run.hpp"

#include <chrono>
#include <cstddef>
#include <format>
#include <fstream>
#include <string>
#include <vector>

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

std::filesystem::path with_fake_gh(LolWorld& world,
                                   const std::vector<std::string>& landed,
                                   std::chrono::milliseconds slow) {
    const auto bin = world.home() / "bin";
    std::filesystem::create_directories(bin);
    const auto log = world.home() / "gh.log";
    const auto count = world.home() / "gh.prs";
    const auto looks = world.home() / "gh.landed"; // looks.1, looks.2, …
    for (std::size_t i = 0; i < landed.size(); ++i) {
        std::ofstream(std::format("{}.{}", looks.string(), i + 1)) << landed[i];
    }
    std::ofstream(bin / "gh") << std::format(
        "#!/bin/sh\n"
        "echo \"$*\" >> '{0}'\n"
        "case \"$*\" in\n"
        "*'object(oid:'*) sleep {4}; n=$(( $(cat '{2}' 2>/dev/null || echo 0) + 1 ));"
        " echo $n > '{2}'; [ -e '{2}'.$n ] || n={3}; cat '{2}'.$n ;;\n"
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
        count.string(),
        looks.string(),
        landed.size(),
        std::chrono::duration<double>(slow).count());
    std::filesystem::permissions(bin / "gh", std::filesystem::perms::owner_all);
    world.path_first(bin);
    world.set("LOL_TEST_CLOCK_SPEED=2000");
    return log;
}

int looks_at_landed(const LolWorld& world) {
    int looks = 0;
    std::ifstream(world.home() / "gh.landed") >> looks;
    return looks;
}

} // namespace lol::e2e
