#include "lol/config/config.hpp"

#include "support/config_fakes.hpp"
#include "support/temp_dir.hpp"
#include <sys/stat.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::Equals;
using lol::config::Code;
using lol::config::Config;
using lol::config::parse;

namespace {

std::string error_of(std::string_view text) {
    auto parsed = parse(text, "config.toml");
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().code == Code::invalid);
    CHECK_FALSE(parsed.error().fix.empty()); // what to do next, whatever is wrong
    return parsed.error().message;
}

} // namespace

TEST_CASE("config: an unknown key names its line and column", "[config]") {
    const auto message = error_of("[mar]\n"
                                  "url = \"https://router.example.com\"\n"
                                  "key = \"k\"\n"
                                  "dialect = \"anthropic\"\n");
    CHECK_THAT(
        message,
        Equals("config.toml:4:1: unknown key \"dialect\" in [mar] — only url and key are read"));
}

TEST_CASE("config: malformed toml carries the parser's position", "[config]") {
    CHECK_THAT(error_of("[mar\nurl = 1\n"), ContainsSubstring("config.toml:1:"));
}

TEST_CASE("config: every rule fails with a positioned message", "[config]") {
    CHECK_THAT(error_of("model = \"opus\"\n"),
               ContainsSubstring("config.toml:1:1: \"model\" is not a provider table"));
    CHECK_THAT(error_of("[mar]\nkey = \"k\"\n"), ContainsSubstring("[mar] needs url"));
    CHECK_THAT(error_of("[mar]\nurl = 3\nkey = \"k\"\n"),
               ContainsSubstring("config.toml:2:7: url must be a string"));
    CHECK_THAT(error_of("[mar]\nurl = \"ftp://x\"\nkey = \"k\"\n"),
               ContainsSubstring("must start with https:// or http://"));
    CHECK_THAT(error_of("[mar]\nurl = \"https://x\"\nkey = \"\"\n"),
               ContainsSubstring("key is empty"));
    CHECK_THAT(error_of("[mar]\nurl = \"https://x\"\nkey = \"$1BAD\"\n"),
               ContainsSubstring("must name an environment variable"));
    CHECK_THAT(error_of("[mar]\nurl = \"https://x\"\nkey = \"!  \"\n"),
               ContainsSubstring("must be followed by a command"));
    CHECK_THAT(error_of("[\"my provider\"]\nurl = \"https://x\"\nkey = \"k\"\n"),
               ContainsSubstring("may only use letters"));
    CHECK_THAT(error_of("[a.b.c]\nurl = \"https://x\"\nkey = \"k\"\n"),
               ContainsSubstring("nests too deep"));
    CHECK_THAT(error_of("[env.x]\nurl = \"https://x\"\nkey = \"k\"\n"),
               ContainsSubstring("profile \"env\" is reserved"));
    CHECK_THAT(
        error_of("[mar]\nurl = \"https://x\"\nkey = \"k\"\n[Mar]\nurl = \"https://y\"\nkey = "
                 "\"k\"\n"),
        ContainsSubstring("config.toml:4:2: provider \"Mar\" clashes with \"mar\""));
    CHECK_THAT(error_of("[empty]\n"), ContainsSubstring("[empty] needs url"));
    CHECK_THAT(error_of("[search]\nurl = \"https://s\"\nbrave = \"$B\"\n"),
               ContainsSubstring("exactly one of url"));
    CHECK_THAT(error_of("[search]\nengine = \"x\"\n"), ContainsSubstring("unknown key \"engine\""));
}

TEST_CASE("config: sort says which of OpenRouter's hosts is asked first", "[config]") {
    const auto at = [](std::string_view url, std::string_view line) {
        return "[or]\nurl = \"" + std::string{url} + "\"\nkey = \"k\"\n" + std::string{line} + "\n";
    };
    constexpr std::string_view kOpenRouter = "https://openrouter.ai/api/v1";
    CHECK_THAT(error_of(at(kOpenRouter, R"(sort = "fastest")")),
               Equals("config.toml:4:8: unknown sort \"fastest\" in [or]"));
    const auto unknown = parse(at(kOpenRouter, R"(sort = "fastest")"), "config.toml");
    REQUIRE_FALSE(unknown.has_value());
    CHECK_THAT(unknown.error().fix, ContainsSubstring(R"("throughput" (the fastest))"));
    CHECK_THAT(error_of(at(kOpenRouter, "sort = 1")),
               ContainsSubstring("config.toml:4:8: sort must be a string"));
    CHECK_THAT(error_of(at(kOpenRouter, R"(sort = "")")), ContainsSubstring("unknown sort \"\""));
    // Useless at any other server, so it is refused as an unknown key is.
    const auto useless = parse(at("https://api.z.ai/v4", R"(sort = "price")"), "config.toml");
    REQUIRE_FALSE(useless.has_value());
    CHECK_THAT(useless.error().message,
               Equals("config.toml:4:8: sort in [or] does nothing: only openrouter.ai has hosts to "
                      "choose from"));
    CHECK(useless.error().fix == "delete the line");
    CHECK_THAT(error_of(at(kOpenRouter, R"(order = "x")")),
               ContainsSubstring("only url, key and sort are read"));

    for (const std::string sort : {"price", "throughput", "latency", "balanced"}) {
        const auto parsed = parse(at(kOpenRouter, "sort = \"" + sort + "\""), "config.toml");
        REQUIRE(parsed.has_value());
        CHECK(parsed->providers.at(0).sort == sort);
    }
    CHECK(parse(at(kOpenRouter, ""), "config.toml").value().providers.at(0).sort.empty());
}

TEST_CASE("config: an error never echoes a literal key or a url", "[config]") {
    const auto message = error_of("[mar]\nurl = \"https://x\"\nkey = \"sk-secret\"\nextra = 1\n");
    CHECK_THAT(message, !ContainsSubstring("sk-secret"));
    const auto url = error_of("[mar]\nurl = \"user:hunter2@host\"\nkey = \"k\"\n");
    CHECK_THAT(url, !ContainsSubstring("hunter2"));
}

TEST_CASE("config: providers keep file order across profiles", "[config]") {
    const auto parsed = parse("[p.z]\nurl = \"https://z\"\nkey = \"k\"\n"
                              "[a]\nurl = \"https://a\"\nkey = \"k\"\n"
                              "[p.b]\nurl = \"https://b\"\nkey = \"k\"\n",
                              "config.toml");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->providers.size() == 3);
    CHECK(parsed->providers[0].name == "p.z");
    CHECK(parsed->providers[1].name == "a");
    CHECK(parsed->providers[2].name == "p.b");
}

TEST_CASE("config: the env profile is reserved whatever its case", "[config]") {
    CHECK_THAT(error_of("[Env.openai]\nurl = \"https://x\"\nkey = \"k\"\n"),
               ContainsSubstring("profile \"env\" is reserved"));
}

TEST_CASE("config: a provider with no key line is keyless", "[config]") {
    const auto parsed = parse("[free]\nurl = \"https://gateway.example.com\"\n", "config.toml");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->providers.size() == 1);
    CHECK(parsed->providers[0].key.empty());
}

TEST_CASE("config: the README example loads, in file order, with profiles", "[config]") {
    const auto parsed = parse(R"(# ~/.lol/config.toml — only where your tokens come from
[router]
url = "https://router.example.com"
key = "…"

[zai]
url = "https://api.z.ai/api/coding/paas/v4"
key = "$ZAI_API_KEY"

[personal.zai]
url = "https://api.z.ai/api/coding/paas/v4"
key = "!pass show zai"

[search]
url = "https://searx.example.com"
)",
                              "config.toml");
    REQUIRE(parsed.has_value());
    const auto& providers = parsed->providers;
    REQUIRE(providers.size() == 3);
    CHECK(providers[0].name == "router");
    CHECK(providers[0].profile.empty());
    CHECK(providers[0].url == "https://router.example.com");
    CHECK(providers[1].name == "zai");
    CHECK(providers[1].key == "$ZAI_API_KEY");
    CHECK(providers[2].name == "personal.zai");
    CHECK(providers[2].profile == "personal");
    CHECK(providers[2].key == "!pass show zai");
    REQUIRE(parsed->search.has_value());
    CHECK(parsed->search.value_or(lol::config::Search{}).url == "https://searx.example.com");
}

TEST_CASE("config: an empty file is an empty config", "[config]") {
    const auto parsed = parse("", "config.toml");
    REQUIRE(parsed.has_value());
    CHECK(parsed->providers.empty());
    CHECK_FALSE(parsed->search.has_value());
}

TEST_CASE("config: load reports unreadable files and treats a missing one as empty", "[config]") {
    const lol::test::TempDir home;
    const auto missing = lol::config::load(home.path() / ".lol" / "config.toml");
    REQUIRE(missing.has_value());
    CHECK(missing->providers.empty());

    const auto dir_instead = lol::config::load(home.path());
    REQUIRE_FALSE(dir_instead.has_value());
    CHECK_THAT(dir_instead.error().message, ContainsSubstring("not a regular file"));

    const auto locked = home.path() / "locked.toml";
    std::ofstream{locked} << "[mar]\n";
    std::filesystem::permissions(locked, std::filesystem::perms::none);
    if (::geteuid() != 0) { // root reads anything
        const auto unreadable = lol::config::load(locked);
        REQUIRE_FALSE(unreadable.has_value());
        CHECK(unreadable.error().code == Code::io);
    }

    const auto file = home.path() / "config.toml";
    std::ofstream{file} << "[mar]\nurl = \"https://x\"\nkey = \"k\"\nnope = 1\n";
    const auto bad = lol::config::load(file);
    REQUIRE_FALSE(bad.has_value());
    CHECK_THAT(bad.error().message, ContainsSubstring(file.string() + ":4:1:"));
}

TEST_CASE("config: save writes 0600 in a 0700 dir and round-trips", "[config]") {
    const lol::test::TempDir home;
    lol::config::test::FakeEnv env;
    env.set("HOME", home.path().string());
    const auto path = lol::config::default_path(env.lookup());
    REQUIRE(path.has_value());
    CHECK(*path == home.path() / ".lol" / "config.toml");

    Config config;
    config.providers = {
        {.name = "mar", .profile = "", .url = "https://router.example.com", .key = "mar_live_x"},
        {.name = "personal.zai", .profile = "personal", .url = "https://api.z.ai/v4", .key = "$Z"},
        {.name = "or",
         .profile = "",
         .url = "https://openrouter.ai/api/v1",
         .key = "$O",
         .sort = "latency"},
    };
    config.search = lol::config::Search{.url = {}, .brave = "$BRAVE_KEY"};
    config.fallbacks = {{.ref = "mar/claude-opus-5-5", .then = {"mar/claude-sonnet-5"}}};
    REQUIRE(lol::config::save(*path, config).has_value());

    struct stat file_stat{};
    REQUIRE(::stat(path->c_str(), &file_stat) == 0);
    CHECK((file_stat.st_mode & 0777) == 0600);
    struct stat dir_stat{};
    REQUIRE(::stat(path->parent_path().c_str(), &dir_stat) == 0);
    CHECK((dir_stat.st_mode & 0777) == 0700);

    const auto loaded = lol::config::load(*path);
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->providers.size() == 3);
    CHECK(loaded->providers[2].sort == "latency");
    CHECK(loaded->providers[0].name == "mar");
    CHECK(loaded->providers[0].key == "mar_live_x");
    CHECK(loaded->providers[1].name == "personal.zai");
    CHECK(loaded->providers[1].profile == "personal");
    REQUIRE(loaded->search.has_value());
    CHECK(loaded->search.value_or(lol::config::Search{}).brave == "$BRAVE_KEY");
    CHECK(loaded->fallbacks == config.fallbacks); // a rewrite by `lol init` keeps them

    // No temp file is left beside it.
    std::size_t entries = 0;
    for ([[maybe_unused]] const auto& entry :
         std::filesystem::directory_iterator{path->parent_path()}) {
        ++entries;
    }
    CHECK(entries == 1);
}

TEST_CASE("config: save keeps provider order through a reload", "[config]") {
    const lol::test::TempDir home;
    const auto path = home.path() / ".lol" / "config.toml";
    Config config;
    config.providers = {
        {.name = "zeta", .profile = "", .url = "https://z.example.com", .key = "$Z"},
        {.name = "work.b", .profile = "work", .url = "https://b.example.com", .key = "!pass b"},
        {.name = "alpha", .profile = "", .url = "https://a.example.com", .key = "a\"q\\"},
        {.name = "work.a", .profile = "work", .url = "https://a.example.com", .key = "$A"},
    };
    REQUIRE(lol::config::save(path, config).has_value());
    const auto loaded = lol::config::load(path);
    REQUIRE(loaded.has_value());
    CHECK(loaded->providers == config.providers);
}

TEST_CASE("config: save refuses a config that would not load back", "[config]") {
    const lol::test::TempDir home;
    const auto path = home.path() / "config.toml";
    const std::string existing = "[mar]\nurl = \"https://m.example.com\"\nkey = \"$M\"\n";
    std::ofstream{path} << existing;
    Config config;
    config.providers = {
        {.name = "work", .profile = "", .url = "https://w.example.com", .key = "$W"},
        {.name = "work.api", .profile = "work", .url = "https://a.example.com", .key = "$A"},
    };
    const auto saved = lol::config::save(path, config);
    REQUIRE_FALSE(saved.has_value());
    CHECK(saved.error().code == Code::invalid);
    // The old file is untouched, and no temp file is left beside it.
    std::string after(std::filesystem::file_size(path), '\0');
    std::ifstream{path, std::ios::binary}.read(after.data(),
                                               static_cast<std::streamsize>(after.size()));
    CHECK(after == existing);
    CHECK(std::distance(std::filesystem::directory_iterator{home.path()},
                        std::filesystem::directory_iterator{}) == 1);
}

TEST_CASE("config: save into an unwritable place fails and leaves nothing", "[config]") {
    const lol::test::TempDir home;
    const auto blocker = home.path() / "file";
    std::ofstream{blocker} << "x";
    const auto saved = lol::config::save(blocker / "config.toml", Config{});
    REQUIRE_FALSE(saved.has_value());
    CHECK(saved.error().code == Code::io);
}

TEST_CASE("config: no HOME is an error with a fix", "[config]") {
    const lol::config::test::FakeEnv env;
    const auto path = lol::config::default_path(env.lookup());
    REQUIRE_FALSE(path.has_value());
    CHECK_FALSE(path.error().fix.empty());
}

TEST_CASE("config: a provider or profile named fallback from before the rules still loads",
          "[config][failover]") {
    const auto provider =
        parse("[fallback]\nurl = \"https://x.example\"\nkey = \"$K\"\n", "config.toml");
    REQUIRE(provider.has_value());
    REQUIRE(provider->providers.size() == 1);
    CHECK(provider->providers[0].name == "fallback");
    CHECK(provider->fallbacks.empty());

    const auto profile =
        parse("[fallback.router]\nurl = \"https://x.example\"\nkey = \"$K\"\n", "config.toml");
    REQUIRE(profile.has_value());
    REQUIRE(profile->providers.size() == 1);
    CHECK(profile->providers[0].profile == "fallback");
    CHECK(profile->fallbacks.empty());
}

TEST_CASE("config: [fallback] takes full refs only, each with a list", "[config][failover]") {
    CHECK_THAT(error_of("[fallback]\n\"glm 5.1\" = [\"or/z-ai/glm-5.1\"]\n"),
               ContainsSubstring("config.toml:2:1: \"glm 5.1\" in [fallback] is not a full ref"));
    CHECK_THAT(error_of("[fallback]\n\"zai/glm-5.1\" = \"or/z-ai/glm-5.1\"\n"),
               ContainsSubstring("needs a list of refs"));
    CHECK_THAT(error_of("[fallback]\n\"zai/glm-5.1\" = []\n"),
               ContainsSubstring("needs a list of refs"));
    CHECK_THAT(error_of("[fallback]\n\"zai/glm-5.1\" = [\"kimi\", 3]\n"),
               ContainsSubstring("\"kimi\" in [fallback] is not a full ref"));

    const auto parsed = parse("[zai]\nurl = \"https://api.z.ai/api/coding/paas/v4\"\nkey = \"$Z\"\n"
                              "[fallback]\n"
                              "\"zai/glm-5.1\" = [\"openrouter/z-ai/glm-5.1\", \"zai/glm-5\"]\n"
                              "\"openrouter/a/b\" = [\"zai/c\"]\n",
                              "config.toml");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->providers.size() == 1); // [fallback] is no provider
    REQUIRE(parsed->fallbacks.size() == 2);
    CHECK(parsed->fallbacks[0].ref == "zai/glm-5.1"); // file order
    CHECK(parsed->fallbacks[0].then ==
          std::vector<std::string>{"openrouter/z-ai/glm-5.1", "zai/glm-5"});
    CHECK(parsed->fallbacks[1].ref == "openrouter/a/b");
}

TEST_CASE("config: save writes through a symlink and keeps the old file as .bak", "[config]") {
    namespace fs = std::filesystem;
    const lol::test::TempDir home;
    // A dotfiles repo: ~/.lol/config.toml links to the tracked file.
    const auto real = home.path() / "dotfiles" / "lol.toml";
    fs::create_directories(real.parent_path());
    const std::string existing = "# my comment\n[mar]\nurl = \"https://m.example.com\"\n";
    std::ofstream{real} << existing;
    const auto link = home.path() / ".lol" / "config.toml";
    fs::create_directories(link.parent_path());
    fs::create_symlink(real, link);

    Config config;
    config.providers = {{.name = "b", .profile = "", .url = "https://b.example.com", .key = "$B"}};
    REQUIRE(lol::config::save(link, config).has_value());
    CHECK(fs::is_symlink(link)); // still the link
    CHECK(lol::config::load(real).value().providers == config.providers);
    const auto bak = real.parent_path() / "lol.toml.bak";
    REQUIRE(fs::exists(bak));
    std::string kept(fs::file_size(bak), '\0');
    std::ifstream{bak, std::ios::binary}.read(kept.data(),
                                              static_cast<std::streamsize>(kept.size()));
    CHECK(kept == existing);
    struct stat st{};
    REQUIRE(::stat(bak.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600); // a key may be in it
}

TEST_CASE("config: save through a link whose file is not there yet writes the file", "[config]") {
    namespace fs = std::filesystem;
    const lol::test::TempDir home;
    // A fresh dotfiles checkout: the link and its directory are there, the file it names is not.
    const auto real = home.path() / "dotfiles" / "lol" / "config.toml";
    fs::create_directories(real.parent_path());
    const auto link = home.path() / ".lol" / "config.toml";
    fs::create_directories(link.parent_path());
    fs::create_symlink(fs::path("../dotfiles/lol/config.toml"), link); // relative, dangling
    Config config;
    config.providers = {{.name = "b", .profile = "", .url = "https://b.example.com", .key = "$B"}};
    REQUIRE(lol::config::save(link, config).has_value());
    CHECK(fs::is_symlink(link)); // still the link
    CHECK(lol::config::load(real).value().providers == config.providers);
}

TEST_CASE("config: save through a link whose directory does not resolve is refused", "[config]") {
    namespace fs = std::filesystem;
    // Each target is what the kernel cannot reach, though it reads like a path to settings.toml
    // or into a directory lol could make: realpath(3) of its directory fails, nothing is written.
    for (const auto* to : {"missing/dir/config.toml",
                           "missing/../settings.toml",
                           "dangling/../settings.toml",
                           "to_missing/../settings.toml"}) {
        CAPTURE(to);
        const lol::test::TempDir home;
        const auto other = home.path() / "settings.toml";
        const std::string theirs = "# not lol's\n";
        std::ofstream{other} << theirs;
        fs::create_symlink(home.path() / "nowhere", home.path() / "dangling");
        fs::create_symlink(fs::path("missing/dir"), home.path() / "to_missing");
        const auto link = home.path() / "config.toml";
        fs::create_symlink(fs::path(to), link);
        Config config;
        config.providers = {
            {.name = "b", .profile = "", .url = "https://b.example.com", .key = "$B"}};
        const auto saved = lol::config::save(link, config);
        CHECK_FALSE(saved.has_value());
        CHECK((saved ? std::string() : saved.error().message).contains("cannot follow the link"));
        CHECK(fs::is_symlink(link));
        std::ifstream in{other};
        CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == theirs);
        CHECK_FALSE(fs::exists(home.path() / "missing"));
    }
}
