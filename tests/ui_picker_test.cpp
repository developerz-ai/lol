#include "lol/ui/picker.hpp"
#include "lol/ui/text.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>
#include <utility>

using namespace lol::ui;
using namespace std::chrono_literals;
using test::key;
using test::text_key;

namespace {

std::vector<std::string> models() {
    return {
        "openai/gpt-5.2",
        "moonshotai/kimi-k3",
        "moonshotai/kimi-k2-thinking",
        "anthropic/claude-opus-4.5",
        "z-ai/glm-5.4",
        "kimik3-lookalike/x",
    };
}

Screen::Options opts(std::size_t rows, std::size_t cols) {
    return {.size = {.rows = rows, .cols = cols}, .style = Style{}, .sync = false};
}

} // namespace

TEST_CASE("ui fuzzy: no match and empty queries", "[ui]") {
    CHECK_FALSE(fuzzy_score("xyz", "moonshotai/kimi-k3").has_value());
    CHECK_FALSE(fuzzy_score("kimi zz", "moonshotai/kimi-k3").has_value()); // every term must match
    CHECK_FALSE(fuzzy_score("toolongquery", "short").has_value());
    CHECK(fuzzy_score("", "anything") == 0);
    CHECK(fuzzy_filter("", models(), 3) == std::vector<std::size_t>{0, 1, 2});
    CHECK(fuzzy_filter("qqq", models(), 3).empty());
}

TEST_CASE("ui fuzzy: word starts and consecutive runs win", "[ui]") {
    // "kimi k3" finds moonshotai/kimi-k3 first (16 § Fuzzy picker).
    const auto top = fuzzy_filter("kimi k3", models(), 3);
    REQUIRE_FALSE(top.empty());
    CHECK(models()[top[0]] == "moonshotai/kimi-k3");
    CHECK(models()[fuzzy_filter("opus", models(), 1).at(0)] == "anthropic/claude-opus-4.5");
    CHECK(models()[fuzzy_filter("GLM", models(), 1).at(0)] == "z-ai/glm-5.4");
    const auto exact = fuzzy_score("glm", "z-ai/glm-5.4");
    const auto scattered = fuzzy_score("glm", "gxlxm");
    REQUIRE(exact.has_value());
    REQUIRE(scattered.has_value());
    CHECK(exact.value_or(0) > scattered.value_or(0));
}

TEST_CASE("ui picker: Esc cancels, Enter on no match does nothing", "[ui]") {
    Picker p{"/model", models()};
    for (const char c : std::string_view{"qqq"}) {
        p.key(text_key(static_cast<char32_t>(c)));
    }
    CHECK(p.matches().empty());
    CHECK(p.key(key(KeyKind::enter)) == FormState::open);
    CHECK(p.key(key(KeyKind::esc)) == FormState::cancelled);
    CHECK_FALSE(p.picked().has_value());
}

TEST_CASE("ui picker: type to filter, arrows to move, Enter to pick", "[ui]") {
    Picker p{"/model", models()};
    for (const char c : std::string_view{"kimi"}) {
        CHECK(p.key(text_key(static_cast<char32_t>(c))) == FormState::open);
    }
    CHECK(p.query() == "kimi");
    p.key(key(KeyKind::down));
    p.key(key(KeyKind::down));
    p.key(key(KeyKind::up));
    p.key(key(KeyKind::backspace));
    CHECK(p.query() == "kim");
    p.key(key(KeyKind::down));
    CHECK(p.key(key(KeyKind::enter)) == FormState::done);
    const auto picked = p.picked();
    REQUIRE(picked.has_value());
    CHECK(models().at(picked.value_or(models().size())).find("kimi") != std::string::npos);
    test::check_golden("picker",
                       test::joined(p.render(60, 8, Style{})) +
                           test::joined(p.render(40, 2, Style{.color = true})));
}

TEST_CASE("ui picker: numbered rows pick with a digit", "[ui]") {
    Picker p{"/resume", {"a", "b", "c"}, true};
    CHECK(p.key(text_key('9')) == FormState::open); // out of range: it is query text
    p.key(key(KeyKind::backspace));
    CHECK(p.key(text_key('2')) == FormState::done);
    CHECK(p.picked() == 1);
}

TEST_CASE("ui picker: a pasted digit filters, it picks nothing", "[ui]") {
    Picker picker{"/resume", {"fix the login", "port 1 to the new API"}, true};
    CHECK(picker.key({KeyKind::pasted, U'1'}) == FormState::open);
    CHECK_FALSE(picker.picked().has_value());
    CHECK(picker.key(test::key(KeyKind::enter)) == FormState::done);
    CHECK(picker.picked() == 1U); // the one with a 1 in it
}

TEST_CASE("ui picker: run on a screen with scripted keys", "[ui]") {
    test::VtSink sink{12, 60};
    Screen screen{sink, opts(12, 60)};
    REQUIRE(screen.open());
    Picker picker{"/model", models()};
    test::ScriptedKeys keys{
        {{text_key('g'), text_key('l')}, {}, {text_key('m'), key(KeyKind::enter)}}};
    const auto i = run_picker(screen, keys, picker, Style{});
    REQUIRE(i.has_value());
    CHECK(models()[*i] == "z-ai/glm-5.4");
    CHECK(sink.vt().screen()[1] == " /model  ❯ gl"); // the last paint before Enter

    sink.fail_writes();
    Picker broken{"/model", models()};
    test::ScriptedKeys none{{}};
    const auto e = run_picker(screen, none, broken, Style{});
    REQUIRE_FALSE(e.has_value());
    CHECK(e.error().code == Code::io);
}

TEST_CASE("ui picker: /resume rows", "[ui]") {
    const std::vector<SessionSummary> sessions{
        {.age = 12min,
         .title = "/feature backups to 3 clouds",
         .status = "stopped",
         .tokens = 1'200'000},
        {.age = 3h, .title = "/planx pricing page", .status = "done"},
        {.age = 30h, .title = "fix flaky auth test", .status = "done", .tokens = 900},
    };
    test::check_golden("resume",
                       test::joined(resume_rows(sessions, 120)) +
                           test::joined(resume_rows(sessions, 60)));
}

TEST_CASE("ui picker: the selected row stays on a short screen", "[ui]") {
    test::VtSink sink{8, 40};
    Screen screen{sink, opts(8, 40)};
    REQUIRE(screen.open());
    std::vector<std::string> items;
    for (int i = 1; i <= 8; ++i) {
        items.push_back(std::format("item {}", i));
    }
    Picker picker{"pick", items};
    test::ScriptedKeys keys{{std::vector<Key>(5, key(KeyKind::down)), {key(KeyKind::esc)}}};
    const auto r = run_picker(screen, keys, picker, Style{});
    REQUIRE_FALSE(r.has_value());
    const auto shown = sink.vt().screen();
    CHECK(std::ranges::find(shown, " ▸ item 6") != shown.end());
}

TEST_CASE("ui picker: in a window that shrank no key is taken for a row that is cut off", "[ui]") {
    test::VtSink sink{24, 40};
    auto options = opts(24, 40);
    options.rest = 20ms;
    Screen screen{sink, options};
    REQUIRE(screen.open());
    std::vector<std::string> items;
    for (int i = 1; i <= 20; ++i) {
        items.push_back(std::format("item {}", i));
    }

    struct Shrinks final : KeySource {
        test::VtSink& sink;
        std::vector<std::string> shown; // when Enter was read

        explicit Shrinks(test::VtSink& s) : sink{s} {}

        std::expected<std::vector<Key>, Error> read(std::chrono::milliseconds /*wait*/) override {
            if (sink.vt().screen().size() == 24) {
                sink.resize_untold(8, 40);
                sink.tell();
                return std::vector<Key>(11, key(KeyKind::down));
            }
            shown = sink.vt().screen();
            return std::vector<Key>{key(KeyKind::enter)};
        }
    } keys{sink};

    Picker picker{"pick", items};
    const auto r = run_picker(screen, keys, picker, Style{});
    REQUIRE(r.has_value());
    CHECK(std::ranges::find(keys.shown, " ▸ " + items[*r]) != keys.shown.end());
}

TEST_CASE("ui picker: Enter takes the marked item, also when the window shrinks with that key",
          "[ui]") {
    // The mark is on an item, not on a row: what was marked when Enter was pressed is meant.
    test::VtSink sink{24, 40};
    auto options = opts(24, 40);
    options.rest = 20ms;
    Screen screen{sink, options};
    REQUIRE(screen.open());
    std::vector<std::string> items;
    for (int i = 1; i <= 10; ++i) {
        items.push_back(std::format("item {}", i));
    }

    struct ShrinksWithEnter final : KeySource {
        test::VtSink& sink;
        bool down = false;

        explicit ShrinksWithEnter(test::VtSink& s) : sink{s} {}

        std::expected<std::vector<Key>, Error> read(std::chrono::milliseconds /*wait*/) override {
            if (!std::exchange(down, true)) {
                return std::vector<Key>(9, key(KeyKind::down));
            }
            CHECK(std::ranges::contains(sink.vt().screen(), " ▸ item 10")); // the user saw it
            sink.resize_untold(6, 40);
            sink.tell();
            return std::vector<Key>{key(KeyKind::enter)};
        }
    } keys{sink};

    Picker picker{"pick", items};
    const auto r = run_picker(screen, keys, picker, Style{});
    REQUIRE(r.has_value());
    CHECK(items[*r] == "item 10");
}

TEST_CASE("ui picker: options cannot drive the terminal", "[ui]") {
    Picker picker{"t\x1b]2;x\a", {"a\rb", "\x1b[2Jc"}};
    for (const auto& l : picker.render(40, 8, Style{})) {
        CHECK(l.find('\x1b') == std::string::npos);
        CHECK(l.find('\r') == std::string::npos);
    }
}
