#include "lol/config/config.hpp"

#include "support/config_fakes.hpp"
#include "support/temp_dir.hpp"
#include <sys/stat.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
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

namespace {

// A config.toml as people have it on a server that is set up from lol on the web.
constexpr std::string_view kBlock =
    "# >>> lol on the web >>> written by your relay: change it there, not here\n"
    "[router]\n"
    "url = \"https://router.example.com\"\n"
    "key = \"from-the-page\"\n"
    "\n"
    "[work.or]\n"
    "url = \"https://openrouter.ai/api/v1\"\n"
    "sort = \"price\"\n"
    "# <<< lol on the web <<<\n";

std::string text_of(const std::filesystem::path& path) {
    std::ifstream in{path, std::ios::binary};
    return {std::istreambuf_iterator<char>(in), {}};
}

struct Saved {
    lol::test::TempDir home;
    std::filesystem::path file = home.path() / "config.toml";

    explicit Saved(std::string_view text) { std::ofstream{file, std::ios::binary} << text; }

    [[nodiscard]] Config load() const {
        auto loaded = lol::config::load(file);
        REQUIRE(loaded.has_value());
        return std::move(*loaded);
    }

    // The file after `change` was saved, which has to read back as it was meant.
    template <class Change>
    std::string after(Change change) const {
        auto config = load();
        change(config);
        const auto before = text_of(file);
        const auto saved = lol::config::save(file, config);
        INFO((saved ? std::string{} : saved.error().message));
        REQUIRE(saved.has_value());
        CHECK(load().providers == config.providers);
        CHECK(text_of(file.string() + ".bak") == before);
        struct stat st{};
        REQUIRE(::stat(file.c_str(), &st) == 0);
        CHECK((st.st_mode & 0777) == 0600);
        return text_of(file);
    }
};

} // namespace

TEST_CASE("config: a save changes only what differs: comments and lol on the web's lines stay",
          "[config]") {
    // Failure first: the file was written anew, without the marks that the relay looks for and
    // without a comment, and the second save wrote over the .bak that still had them.
    const std::string mine = "# ask Bob — he has the key\n"
                             "[zai]   # the plan\n"
                             "url = \"https://api.z.ai/v4\"  # über alles\n"
                             "key = \"old\" # from the safe\n"
                             "\n";
    const std::string rest = "\n"
                             "# when z.ai is down\n"
                             "[fallback]\n"
                             "\"zai/glm-5.1\" = [\"router/glm-5.1\"] # the same one\n";
    const auto whole = mine + std::string{kBlock} + rest;
    const Saved at{whole};

    SECTION("a key") {
        auto expected = whole;
        expected.replace(expected.find("\"old\""), 5, "'new'");
        CHECK(at.after([](Config& c) { c.providers[0].key = "new"; }) == expected);
    }
    SECTION("a new provider comes last, and a second save keeps it all as well") {
        const auto first = at.after([](Config& c) {
            c.providers.push_back({.name = "lab.own",
                                   .profile = "lab",
                                   .url = "https://own.example.com",
                                   .key = "k1"});
        });
        CHECK(first == whole + "\n[lab.own]\nurl = 'https://own.example.com'\nkey = 'k1'\n");
        const auto second = at.after([](Config& c) { c.providers.back().key = "k2"; });
        CHECK(second == whole + "\n[lab.own]\nurl = 'https://own.example.com'\nkey = 'k2'\n");
    }
    SECTION("one that goes takes its own lines along") {
        CHECK(at.after([](Config& c) { c.providers.erase(c.providers.begin()); }) ==
              "# ask Bob — he has the key\n\n" + std::string{kBlock} + rest);
    }
    SECTION("a key that goes, and one that comes") {
        const auto keyless = at.after([](Config& c) { c.providers[0].key.clear(); });
        CHECK(keyless.contains("# über alles\n\n# >>> lol"));
        const auto keyed = at.after([](Config& c) { c.providers[0].key = "$Z"; });
        CHECK(keyed.contains("# über alles\nkey = '$Z'\n\n# >>> lol"));
    }
    SECTION("nothing differs") {
        CHECK(at.after([](Config&) {}) == whole);
    }
}

TEST_CASE("config: a save changes a table in whatever way it is written", "[config]") {
    const auto after = [](std::string_view text, auto change) { return Saved{text}.after(change); };
    const auto key = [](Config& c) { c.providers[0].key = "new"; };
    const auto url = [](Config& c) { c.providers[0].url = "https://b.example"; };
    const auto gone = [](Config& c) { c.providers.erase(c.providers.begin()); };
    CHECK(after("a = { url = \"https://a.example\" } # mine\n", key) ==
          "a = { url = 'https://a.example', key = 'new' } # mine\n");
    CHECK(after("[work]\nrouter.url = \"https://a.example\"\n# mine\n", key) ==
          "[work]\nrouter.url = \"https://a.example\"\nrouter.key = 'new'\n# mine\n");
    CHECK(after("  [a]\n  url = \"https://a.example\"", key) ==
          "  [a]\n  url = \"https://a.example\"\n  key = 'new'\n");
    CHECK(after("[ \"a\" ]\n\"url\" = \"\"\"\nhttps://a.example\"\"\" # mine\nkey='k'\n", url) ==
          "[ \"a\" ]\n\"url\" = 'https://b.example' # mine\nkey='k'\n");
    CHECK(after("[a]\r\nurl = \"https://a.example\" # mine\r\nkey = \"k\"\r\n", key) ==
          "[a]\r\nurl = \"https://a.example\" # mine\r\nkey = 'new'\r\n");
    CHECK(after("# mine\na.url = \"https://a.example\"\nb.url = \"https://b.example\"\n", gone) ==
          "# mine\nb.url = \"https://b.example\"\n");

    CHECK(after("# mine", [](Config& c) {
              c.providers.push_back(
                  {.name = "a", .profile = "", .url = "https://a.example", .key = ""});
          }) == "# mine\n\n[a]\nurl = 'https://a.example'\n");

    // What cannot be changed in place is written anew, with every comment that has its own line.
    const auto anew =
        after("# mine\n[home]\n# and this\n[home.a]\nurl = \"https://a.example\"\n\n" +
                  std::string{kBlock},
              gone);
    CHECK(anew.contains("\n# mine\n# and this\n"));
    CHECK(anew.contains(kBlock));
    CHECK_FALSE(anew.contains("[home]"));
}

TEST_CASE("config: a provider that goes leaves the comments between its lines", "[config]") {
    const std::string next = "[b]\nurl = \"https://b.example\"\n";
    const auto gone = [&](const std::string& text) {
        return Saved{text + next}.after([](Config& c) { c.providers.erase(c.providers.begin()); });
    };
    CHECK(gone("# above\n\n[a]\n# the plan until May\n\nurl = \"https://a.example\"\n"
               "  # from the safe\nkey = \"k\" # goes\n# below\n\n") ==
          "# above\n\n# the plan until May\n  # from the safe\n# below\n\n" + next);
    CHECK(gone("[a]\n# mine\nurl = \"https://a.example\"\n\n") == "# mine\n\n" + next);
    CHECK(gone("[a]\n\nurl = \"https://a.example\"\n\n") == next);
    // That is no comment, it is the key.
    CHECK(gone("[a]\nurl = \"https://a.example\"\nkey = \"\"\"\n#k\"\"\"\n\n") == next);
}

TEST_CASE("config: a file that is written anew keeps the marks of lol on the web",
          "[config][failover]") {
    // A new row of [fallback] has no place of its own in the old file.
    const auto add_row = [](Config& c) {
        c.fallbacks = {{.ref = "zai/glm-5.1", .then = {"b/glm-5.1"}}};
    };
    const std::string zai = "[zai]\nurl = \"https://api.z.ai/v4\"\n\n";
    SECTION("with nothing between them") {
        const std::string marks = "# >>> lol on the web >>> written by your relay\n"
                                  "# none yet\n"
                                  "# <<< lol on the web <<<";
        const auto text = Saved{"# mine\n" + zai + marks + "\n# below\n"}.after(add_row);
        CHECK(text.contains("\n" + marks + "\n"));
        CHECK(text.find("lol on the web >>>") == text.rfind("lol on the web >>>"));
        CHECK(text.find("# none yet") == text.rfind("# none yet"));
        CHECK(text.contains("\n# mine\n# below\n"));
    }
    SECTION("and takes no line of a key for a comment, nor for a mark") {
        const auto gone = [&](Config& c) {
            add_row(c);
            c.providers.erase(c.providers.begin());
        };
        const std::string marked =
            "# >>> lol on the web >>> x\n#marked\n# <<< lol on the web <<<\n";
        // The last one is the same text as the real block: which of them it is, its place says.
        for (const auto& inside : {std::string{"#secret\n  # of\n"}, marked, std::string{kBlock}}) {
            const auto old = std::format("# mine\n[old]\nurl = \"https://old.example\"\n"
                                         "key = \"\"\"\n{}\"\"\"\n# below\n{}",
                                         inside,
                                         zai);
            const auto without = Saved{old}.after(gone);
            CHECK(without.contains("\n# mine\n# below\n"));
            CHECK_FALSE(without.contains("lol on the web"));
            const Saved both{old + std::string{kBlock}};
            CHECK(std::ranges::count(
                      both.load().providers, true, &lol::config::Provider::from_web) == 2);
            const auto text = both.after(gone);
            CHECK(text.contains("\n# mine\n# below\n"));
            CHECK(text.contains(kBlock));
            CHECK(text.find("lol on the web >>>") == text.rfind("lol on the web >>>"));
            for (const auto* part : {"#secret", "# of", "#marked"}) {
                CHECK_FALSE(without.contains(part));
                CHECK_FALSE(text.contains(part));
            }
        }
    }
    SECTION("below as many lines of comments as a file can have") {
        // Each of them began a new search for the marks: minutes, and ctest ends this after two.
        std::string many;
        for (std::size_t i = 0; i < 450'000; ++i) {
            many += "#\n";
        }
        const auto text = Saved{many + zai + std::string{kBlock}}.after(add_row);
        CHECK(text.contains(many));
        CHECK(text.contains(kBlock));
    }
}

TEST_CASE("config: what lol on the web wrote is not changed here", "[config]") {
    const auto text = "[zai]\nurl = \"https://api.z.ai/v4\"\n\n" + std::string{kBlock};
    const Saved at{text};
    auto config = at.load();
    REQUIRE(config.providers.size() == 3);
    CHECK_FALSE(config.providers[0].from_web);
    CHECK(config.providers[1].from_web);
    CHECK(config.providers[2].from_web);
    SECTION("another key") {
        config.providers[1].key = "mine";
    }
    SECTION("gone: the relay would write it again") {
        config.providers.erase(config.providers.begin() + 1);
    }
    const auto saved = lol::config::save(at.file, config);
    REQUIRE_FALSE(saved.has_value());
    CHECK_THAT(saved.error().message, ContainsSubstring("router comes from lol on the web"));
    CHECK_THAT(saved.error().fix, ContainsSubstring("lol connect"));
    CHECK(text_of(at.file) == text);
    CHECK_FALSE(std::filesystem::exists(at.file.string() + ".bak"));
}

TEST_CASE("config: lines of lol on the web without their last mark are nobody's", "[config]") {
    const auto config = parse(kBlock.substr(0, kBlock.rfind("# <<<")), "config.toml");
    REQUIRE(config.has_value());
    CHECK_FALSE(config->providers.at(0).from_web);
}
