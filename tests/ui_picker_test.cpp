#include "lol/ui/picker.hpp"
#include "lol/ui/text.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>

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

TEST_CASE("ui picks: arrows change answers, digits jump rows, Enter accepts", "[ui]") {
    PicksForm form{
        {{.question = "Pay for a z.ai coding plan to run workers on GLM?",
          .options = {"no, use the router", "yes"}},
         {.question = "Pricing page style", .options = {"match the docs site", "bold landing"}}}};
    test::check_golden("picks",
                       test::joined(form.render(110, 60s, Style{})) +
                           test::joined(form.render(60, std::nullopt, Style{.color = true})));
    CHECK_FALSE(form.touched());
    form.key(text_key('2'));
    form.key(key(KeyKind::right));
    form.key(key(KeyKind::right)); // stays on the last option
    form.key(key(KeyKind::up));
    form.key(key(KeyKind::left)); // stays on the first
    CHECK(form.touched());
    CHECK(form.key(key(KeyKind::enter)) == FormState::done);
    CHECK(form.picks()[0].chosen == 0);
    CHECK(form.picks()[1].chosen == 1);
    CHECK(form.key(key(KeyKind::ctrl_c)) == FormState::cancelled);
}

TEST_CASE("ui picks: untouched for the timeout means the defaults", "[ui]") {
    test::VtSink sink{10, 80};
    Screen screen{sink, opts(10, 80)};
    REQUIRE(screen.open(1));
    test::FakeClock clock;
    PicksForm form{{{.question = "q1", .options = {"a", "b"}}}};

    // Each read moves the clock 20 s: three reads and the 60 s are up.
    struct TickingKeys final : KeySource {
        test::FakeClock& clock;

        explicit TickingKeys(test::FakeClock& c) : clock(c) {}

        std::expected<std::vector<Key>, Error>
        read(std::chrono::milliseconds /*timeout*/) override {
            clock.advance(20s);
            return std::vector<Key>{};
        }
    } ticking{clock};

    const auto chosen = run_picks(screen, ticking, form, Style{}, 60s, [&] { return clock.now; });
    REQUIRE(chosen.has_value());
    CHECK(*chosen == std::vector<std::size_t>{0});
    CHECK(sink.vt().screen()[1] == " Before I start — 1 pick (defaults in 20 s):");

    test::ScriptedKeys cancel{{{key(KeyKind::ctrl_c)}}};
    PicksForm again{{{.question = "q1", .options = {"a", "b"}}}};
    const auto r = run_picks(screen, cancel, again, Style{}, 60s, [&] { return clock.now; });
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == Code::cancelled);
}

TEST_CASE("ui picker: run on a screen with scripted keys", "[ui]") {
    test::VtSink sink{12, 60};
    Screen screen{sink, opts(12, 60)};
    REQUIRE(screen.open(1));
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

TEST_CASE("ui picker: /model walks profile → provider → model, skipping single options", "[ui]") {
    const std::vector<ModelChoice> all{
        {.profile = "work", .provider = "router", .model = "opus"},
        {.profile = "work", .provider = "router", .model = "glm"},
        {.profile = "home", .provider = "openrouter", .model = "kimi"},
        {.profile = "home", .provider = "zai", .model = "glm"}};
    using V = std::vector<std::string>;
    CHECK(level_options(all, 0, "", "") == V{"work", "home"});
    CHECK(level_options(all, 1, "home", "") == V{"openrouter", "zai"});
    CHECK(level_options(all, 2, "work", "router") == V{"opus", "glm"});

    test::VtSink sink{12, 60};
    Screen screen{sink, opts(12, 60)};
    REQUIRE(screen.open(1));
    // Pick "work" (second key: down from "work"? no: type it), provider is single, then "glm".
    test::ScriptedKeys keys{
        {{text_key('w'), key(KeyKind::enter)}, {text_key('g'), key(KeyKind::enter)}}};
    const auto c = run_model_picker(screen, keys, all, Style{});
    REQUIRE(c.has_value());
    CHECK(c->profile == "work");
    CHECK(c->provider == "router");
    CHECK(c->model == "glm");

    // Typed ahead in one read: the keys the profile picker did not use go to the model picker.
    test::ScriptedKeys ahead{
        {{text_key('w'), key(KeyKind::enter), text_key('g'), key(KeyKind::enter)}}};
    const auto typed = run_model_picker(screen, ahead, all, Style{});
    REQUIRE(typed.has_value());
    CHECK(typed.value_or(ModelChoice{}).model == "glm");

    const auto none = run_model_picker(screen, keys, {}, Style{});
    REQUIRE_FALSE(none.has_value());
    CHECK(none.error().code == Code::invalid);
}

TEST_CASE("ui picker: /resume rows", "[ui]") {
    const std::vector<SessionSummary> sessions{
        {.age = 12min,
         .title = "/feature backups to 3 clouds",
         .status = "stopped: Esc",
         .done = 2,
         .total = 5,
         .prs_merged = 1,
         .prs_planned = 3,
         .tokens = 1'200'000},
        {.age = 3h,
         .title = "/planx pricing page",
         .status = "done",
         .note = "plan 2026/12/14/102-pricing-page"},
        {.age = 30h, .title = "fix flaky auth test", .status = "done", .note = "PR #88 merged"},
        {.age = 50h, .title = "/init", .status = "done"},
    };
    test::check_golden("resume",
                       test::joined(resume_rows(sessions, 120)) +
                           test::joined(resume_rows(sessions, 60)));
}

TEST_CASE("ui picks: a key that does nothing does not stop the default timer", "[ui]") {
    test::VtSink sink{10, 80};
    Screen screen{sink, opts(10, 80)};
    REQUIRE(screen.open(1));
    test::FakeClock clock;
    PicksForm form{{{.question = "q1", .options = {"a", "b"}}}};

    // A stray key first, then nothing; each read moves the clock 20 s. Bounded: it fails rather
    // than spin if the deadline is never enforced.
    struct StrayThenIdle final : KeySource {
        test::FakeClock& clock;
        int reads = 0;

        explicit StrayThenIdle(test::FakeClock& c) : clock(c) {}

        std::expected<std::vector<Key>, Error>
        read(std::chrono::milliseconds /*timeout*/) override {
            clock.advance(20s);
            if (++reads > 10) {
                return std::unexpected(
                    Error{.code = Code::io, .message = "still waiting", .fix = ""});
            }
            if (reads == 1) {
                // Backspace, an unknown key, and a digit past the last row: none of them act.
                return std::vector<Key>{
                    key(KeyKind::other), key(KeyKind::backspace), text_key('9')};
            }
            return std::vector<Key>{};
        }
    } keys{clock};

    const auto chosen = run_picks(screen, keys, form, Style{}, 60s, [&] { return clock.now; });
    REQUIRE(chosen.has_value());
    CHECK(chosen.value_or(std::vector<std::size_t>{}) == std::vector<std::size_t>{0});
    CHECK_FALSE(form.touched());
}

TEST_CASE("ui picks: a key, then walking away, still ends the wait", "[ui]") {
    test::VtSink sink{10, 80};
    Screen screen{sink, opts(10, 80)};
    REQUIRE(screen.open(1));
    test::FakeClock clock;
    PicksForm form{{{.question = "q1", .options = {"a", "b"}}}};

    // Right at 20 s (the answer is now `b`), then nothing; each read moves the clock 20 s. The
    // idle clock restarts on the key, so the wait ends 60 s after it. Bounded: fails rather than
    // spin if the deadline is never enforced.
    struct ActThenIdle final : KeySource {
        test::FakeClock& clock;
        int reads = 0;

        explicit ActThenIdle(test::FakeClock& c) : clock(c) {}

        std::expected<std::vector<Key>, Error>
        read(std::chrono::milliseconds /*timeout*/) override {
            clock.advance(20s);
            if (++reads > 10) {
                return std::unexpected(
                    Error{.code = Code::io, .message = "still waiting", .fix = ""});
            }
            if (reads == 1) {
                return std::vector<Key>{key(KeyKind::right)};
            }
            if (reads == 4) {
                // Arrives with the clock at 80 s, the deadline: it must not be dispatched.
                return std::vector<Key>{key(KeyKind::left)};
            }
            return std::vector<Key>{};
        }
    } keys{clock};

    const auto start = clock.now;
    const auto chosen = run_picks(screen, keys, form, Style{}, 60s, [&] { return clock.now; });
    REQUIRE(chosen.has_value());
    CHECK(chosen.value_or(std::vector<std::size_t>{}) == std::vector<std::size_t>{1});
    CHECK(clock.now - start == 80s);
    CHECK(keys.reads == 4);
    CHECK(sink.vt().screen()[1] == " Before I start — 1 pick (accepting in 20 s):");
}

TEST_CASE("ui picks: on a narrow row the chosen answer stays visible", "[ui]") {
    PicksForm form{{{.question = "Pay for a z.ai coding plan to run workers on GLM?",
                     .options = {"no, use the router", "yes"}}}};
    form.key(key(KeyKind::right));
    const auto rows = form.render(40, std::nullopt, Style{});
    REQUIRE(rows.size() == 3);
    CHECK(rows[1].find("▸ yes") != std::string::npos);
    CHECK(text::width(rows[1]) <= 40);
}

TEST_CASE("ui picker: the selected row stays on a short screen", "[ui]") {
    test::VtSink sink{8, 40};
    Screen screen{sink, opts(8, 40)};
    REQUIRE(screen.open(1));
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

TEST_CASE("ui picker: options cannot drive the terminal", "[ui]") {
    Picker picker{"t\x1b]2;x\a", {"a\rb", "\x1b[2Jc"}};
    for (const auto& l : picker.render(40, 8, Style{})) {
        CHECK(l.find('\x1b') == std::string::npos);
        CHECK(l.find('\r') == std::string::npos);
    }
    PicksForm form{{{.question = "q\r", .options = {"\x1b[2Ja", "b"}}}};
    for (const auto& l : form.render(80, std::nullopt, Style{})) {
        CHECK(l.find('\x1b') == std::string::npos);
        CHECK(l.find('\r') == std::string::npos);
    }
}
