#include "lol/app/profiles.hpp"
#include "lol/store/kv.hpp"

#include "support/store_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <map>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::app;
using lol::config::Provider;
namespace kv = lol::store::kv;

namespace {

Provider provider(std::string name, std::string profile) {
    return {.name = std::move(name),
            .profile = std::move(profile),
            .url = "https://user:url-secret@router.example.com",
            .key = "key-secret"};
}

// Two orgs, a router each. `lists` is what they answer; a provider not in it does not.
struct Desk {
    lol::store::test::TempDir dir;
    lol::store::Db db = std::move(*lol::store::Db::open(lol::store::test::paths_of(dir).db()));
    std::vector<Provider> providers{provider("work.router", "work"),
                                    provider("personal.router", "personal")};
    std::map<std::string, std::vector<std::string>, std::less<>> lists{
        {"work.router", {"glm-5.4-mini", "glm-5.4"}}, {"personal.router", {"claude-opus-5-5"}}};
    int asked = 0;

    std::string use(std::string_view profile) {
        const auto done = use_profile(
            profile,
            providers,
            db,
            [this](const Provider& p) -> std::expected<std::vector<std::string>, NoList> {
                ++asked;
                const auto it = lists.find(p.name);
                if (it == lists.end()) {
                    return std::unexpected(NoList{.why = "no answer",
                                                  .look = "check the network",
                                                  .change = {},
                                                  .key = false});
                }
                return it->second;
            });
        return done ? *done : done.error().message + " | " + done.error().fix;
    }

    std::string show() { return show_profiles(providers, db).value(); }

    std::string saved(std::string_view key) { return kv::get(db, key).value().value_or(""); }

    void pick(std::string_view ref) { REQUIRE(kv::set(db, "default_model", ref)); } // `/model`
};

} // namespace

TEST_CASE("app: use refuses a profile it cannot tell, and changes nothing", "[app]") {
    Desk desk;
    desk.providers.push_back(provider("perf.router", "perf"));
    desk.pick("work.router/glm-5.1");
    CHECK(desk.use("acme") == "no profile acme: there are work, personal, perf | lol use");
    CHECK(desk.use("wrok") == "no profile wrok: there are work, personal, perf | lol use work");
    CHECK(desk.use("persnal").ends_with(" | lol use personal"));
    CHECK(desk.use("per") == "more than one profile starts with per: personal, perf | "
                             "type more of its name");
    CHECK(desk.asked == 0);
    CHECK(desk.saved("default_model") == "work.router/glm-5.1");
}

TEST_CASE("app: use keeps the model in force when the profile's list cannot be read", "[app]") {
    Desk desk;
    desk.pick("work.router/glm-5.1");
    desk.lists.erase("personal.router");
    CHECK(desk.use("personal") == "personal.router: no answer | check the network");
    desk.lists["personal.router"] = {};
    CHECK(desk.use("personal") ==
          "personal.router lists no model | name one: /model personal.router/<model>");
    CHECK(desk.saved("default_model") == "work.router/glm-5.1");
}

TEST_CASE("app: use goes back and forth between two routers, each on its last model", "[app]") {
    Desk desk;
    desk.pick("work.router/glm-5.1");
    REQUIRE(kv::set(desk.db, "all_on_main", "1")); // "from now on just glm 5.1"
    CHECK(desk.use("personal") == "using personal: personal.router/claude-opus-5-5");
    CHECK(desk.saved("default_model") == "personal.router/claude-opus-5-5");
    CHECK(desk.saved("all_on_main").empty()); // as a /model pick ends it
    CHECK(desk.asked == 1);

    desk.lists.clear(); // offline: the last model needs no list
    CHECK(desk.use("w") == "using work: work.router/glm-5.1");
    desk.pick("work.router/glm-5.4");
    CHECK(desk.use("personal") == "using personal: personal.router/claude-opus-5-5");
    CHECK(desk.use("work") == "using work: work.router/glm-5.4");
    CHECK(desk.asked == 1);
}

TEST_CASE("app: use on the profile in force keeps what was picked there", "[app]") {
    Desk desk;
    CHECK(desk.use("work") == "using work: work.router/glm-5.4"); // none yet: the strongest
    desk.pick("work.router/glm-5.4-mini");
    REQUIRE(kv::set(desk.db, "all_on_main", "1"));
    CHECK(desk.use("work") == "using work: work.router/glm-5.4-mini");
    CHECK(desk.saved("all_on_main") == "1");
}

TEST_CASE("app: use passes over a last model whose provider is gone", "[app]") {
    Desk desk;
    desk.pick("work.old/glm-4");
    CHECK(desk.show() == "  work      its strongest coding model\n"
                         "  personal  its strongest coding model");
    CHECK(desk.use("work") == "using work: work.router/glm-5.4");
    CHECK(desk.saved("last_model:work").empty());
}

TEST_CASE("app: use alone shows the profiles, asks nobody and prints no secret", "[app]") {
    Desk desk;
    desk.providers.push_back(provider("ollama", ""));
    CHECK(desk.show() == "* work      its strongest coding model\n" // as a first run picks it
                         "  personal  its strongest coding model\n"
                         "  default   its strongest coding model");
    desk.pick("work.router/glm-5.1");
    (void)desk.use("personal");
    const auto shown = desk.show();
    CHECK(shown == "  work      work.router/glm-5.1\n"
                   "* personal  personal.router/claude-opus-5-5\n"
                   "  default   its strongest coding model");
    CHECK_FALSE(shown.contains("secret"));
    CHECK(desk.asked == 1);
}

TEST_CASE("app: with one profile, use alone is one line", "[app]") {
    Desk desk;
    desk.providers = {provider("router", "")};
    desk.pick("router/glm-5.4");
    CHECK(desk.show() == "default is the only profile: router/glm-5.4");
}
