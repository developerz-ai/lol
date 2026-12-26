#include "lol/app/public_text.hpp"

#include <boost/regex.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <system_error>

namespace fs = std::filesystem;
using namespace lol::app;

namespace {

std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

std::string line(std::string_view message) {
    return public_log_line(std::format("2026-12-16T08:01:46.123 4242 warn {}", message));
}

// `{:.2f}`, `{n}` → `{}`
std::string bare(std::string_view format) {
    return boost::regex_replace(std::string{format}, boost::regex{R"(\{[^}]*\})"}, "{}");
}

} // namespace

TEST_CASE("public text: a log line shows no command, path, host or name", "[app]") {
    for (const std::string message : {
             "reaped group 12 left by pid 34: curl https://intern.acme.test -H secret",
             "reap: group 12 (deploy acme-shop) survived SIGKILL",
             "kv put probe:v2:acme-router:https://intern.acme.test: /home/user/acme-shop",
             "gate check: git: fatal: bad revision 'feature/acme-launch'",
             "provider acme-router: unknown acme thing",
             "repl: submit kind=1 name=acme-release",
             "worktrees: cannot lock /home/user/acme-shop: /home/user",
             "listing acme-router: acme-router/acme-1: 401 no such acme user",
             "something acme nobody listed",
             "acme: acme",
         }) {
        const auto shown = line(message);
        INFO(shown);
        CHECK_FALSE(shown.empty());
        for (const auto* hidden : {"acme", "jane", "secret", "curl", "deploy", "/home"}) {
            CHECK_FALSE(shown.contains(hidden));
        }
    }
}

TEST_CASE("public text: a log line keeps what helps", "[app]") {
    constexpr std::string_view kHead = "2026-12-16T08:01:46.123 4242 warn ";
    const auto shown = [&](std::string_view message) {
        const auto out = line(message);
        REQUIRE(out.starts_with(kHead));
        return out.substr(kHead.size());
    };
    CHECK(shown("repl: run ended, exit 2 paused=false") == "repl: run ended, exit 2 paused=false");
    CHECK(shown("repl: submit kind=1 name=resume") == "repl: submit kind=1 name=resume");
    CHECK(shown("repl: submit kind=0 name=") == "repl: submit kind=0 name=");
    CHECK(shown("--max-cost reached: $1.50") == "--max-cost reached: $1.50");
    CHECK(shown("saving messages: lol.db is busy: database is locked") ==
          "saving messages: lol.db is busy: database is locked");
    CHECK(shown("listing mar: mar/opus-1: 429 slow down, jane") == "listing … HTTP 429 …");
    CHECK(shown("update check: GET https://x.test/a: HTTP 503") == "update check: … HTTP 503");
    CHECK(shown("update: /home/user/bin/lol update: exit 1: lol: SHA256SUMS of v1.12.0 is not "
                "signed by the lol release key") ==
          "update: … is not signed by the lol release key");
    CHECK(shown("guard: " + std::generic_category().message(ENOSPC)) ==
          "guard: " + std::generic_category().message(ENOSPC));
    CHECK(shown("maintenance: database disk image is malformed") ==
          "maintenance: database disk image is malformed");
}

TEST_CASE("public text: what is no log line is not shown", "[app]") {
    for (const std::string_view text : {
             "",
             "fatal: not a git repository",
             "2026-12-16T08:01:46.123",
             "2026-12-16T08:01:46.123 jane warn repl: interrupt",
             "2026-12-16T08:01:46.123 4242 acme repl: interrupt",
             "2026-12-16 08:01:46.123 4242 warn repl: interrupt",
         }) {
        CHECK(public_log_line(text).empty());
    }
}

// A new log line needs a decision: which of its parts may be in a public issue.
TEST_CASE("public text: every line lol logs has its shape", "[app]") {
    std::set<std::string> known;
    for (const auto shape : log_shapes()) {
        known.insert(bare(shape));
    }
    const boost::regex call{R"re(log::(?:info|warn)\(\s*"((?:[^"\\]|\\.)*)")re"};
    const boost::regex any{R"(log::(?:info|warn)\()"};
    std::size_t checked = 0;
    for (const auto& entry :
         fs::recursive_directory_iterator(fs::path{LOL_SOURCE_DIR} / "src" / "lol")) {
        if (entry.path().extension() != ".cpp") {
            continue;
        }
        const auto source = slurp(entry.path());
        const auto calls = std::distance(boost::sregex_iterator{source.begin(), source.end(), any},
                                         boost::sregex_iterator{});
        std::ptrdiff_t literal = 0;
        for (boost::sregex_iterator it{source.begin(), source.end(), call}, end; it != end; ++it) {
            const auto format = bare((*it)[1].str());
            INFO(entry.path().filename().string()
                 << " logs \"" << format << "\": add it to kShapes in app/public_text.cpp");
            CHECK(known.contains(format));
            ++literal;
            ++checked;
        }
        INFO(entry.path().string() << ": a log call without a literal format");
        CHECK(calls == literal);
    }
    CHECK(checked > 40);
}

TEST_CASE("public text: a model id keeps its known words only", "[app]") {
    CHECK(public_model("mar/claude-opus-5-5") == "claude-opus-5-5");
    CHECK(public_model("openrouter/z-ai/glm-5.4") == "glm-5.4");
    CHECK(public_model("ollama/llama3.1:8b") == "llama3.1:8b");
    CHECK(public_model("openai/gpt-4o-mini") == "gpt-4o-mini");
    CHECK(public_model("azure/gpt-4o-acme-prod") == "gpt-4o-…-…");
    CHECK(public_model("openai/ft:gpt-4o:acme::x1") == "…:gpt-4o:…::x1");
    CHECK(public_model("local//home/user/acme.gguf") == "….gguf");
    CHECK(public_model("") == "none");
    CHECK(public_model("anthropic/claude-3-5-sonnet-20241022") == "claude-3-5-sonnet-20241022");
    CHECK(public_model("openai/gpt-4o-2024-08-06") == "gpt-4o-2024-08-06");
    CHECK(public_model("openai/gpt-4o-918273645") == "gpt-4o-…"); // an account's number
    CHECK(public_model("router/gpt-4o-20999999") == "gpt-4o-…");  // no date
}

TEST_CASE("public text: tools, versions, distros", "[app]") {
    CHECK(public_tool("bash") == "bash");
    CHECK(public_tool("acme_deploy") == "…");
    CHECK(public_version("7.0.3-44-acme") == "7.0.3");
    CHECK(public_version("acme") == "unknown");
    CHECK(public_distro("NAME=\"Ubuntu\"\nID=ubuntu\nVERSION_ID=\"26.04\"\n") == "ubuntu 26.04");
    CHECK(public_distro("ID=arch") == "arch");
    CHECK(public_distro("ID=acmeos\nID_LIKE=\"acmebase debian\"\n") == "like debian");
    CHECK(public_distro("ID=acmeos\n") == "unknown");
    CHECK(public_distro("") == "unknown");
}

TEST_CASE("public text: every tool in the inventory has its name shown", "[app]") {
    const auto inventory = slurp(fs::path{LOL_SOURCE_DIR} / "docs" / "tool-inventory.md");
    const boost::regex row{R"(^\| `([a-z_]+)` \|)"};
    std::size_t tools = 0;
    for (boost::sregex_iterator it{inventory.begin(), inventory.end(), row}, end; it != end; ++it) {
        CHECK(public_tool((*it)[1].str()) == (*it)[1].str());
        ++tools;
    }
    CHECK(tools > 10);
}
