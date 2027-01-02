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

namespace {

// Four sessions somebody comes back to: two runs that stopped, two that say no more than before.
std::vector<SessionSummary> four_sessions() {
    return {
        {.age = 12min,
         .title = "/feature backups to 3 clouds",
         .status = "stopped",
         .tokens = 1'200'000,
         .done = 7,
         .total = 12,
         .prs_merged = 2,
         .prs_opened = 3,
         .plan = "101-backups"},
        {.age = 3h, .title = "/planx pricing page", .status = "done"},
        {.age = 30h, .title = "fix flaky auth test", .status = "done", .tokens = 900},
        {.age = 50h,
         .title = "/goal move the shop to the new payment API",
         .status = "stopped: no answer from the provider",
         .tokens = 310'000,
         .done = 3,
         .total = 9,
         .prs_opened = 1,
         .plan = "102-payments"},
    };
}

} // namespace

TEST_CASE("ui picker: /resume rows", "[ui]") {
    const auto sessions = four_sessions();
    std::string shown;
    for (const std::size_t width : {160UZ, 100UZ, 80UZ, 60UZ, 40UZ}) {
        shown += std::format("{} columns\n", width) + test::joined(resume_rows(sessions, width));
    }
    test::check_golden("resume", shown);
}

TEST_CASE("ui picker: a wide terminal shows more of the titles, and no fact goes for it", "[ui]") {
    auto sessions = four_sessions();
    CHECK_FALSE(resume_rows(sessions, 80).at(3).contains("payment API"));
    const auto wide = resume_rows(sessions, 160);
    CHECK(wide.at(3).contains("/goal move the shop to the new payment API  stopped"));
    CHECK(wide.at(3).contains("102-payments"));
    CHECK(wide.at(0).contains("101-backups"));
}

TEST_CASE("ui picker: a search finds what a row has no room for, and what was typed there",
          "[ui]") {
    Picker picker{
        "/resume",
        {"now  /goal move the sh…  done", "1 h  why is it slow  done", "2 h  refinery fund"},
        true,
        {{.whole = "/goal move the shop to the new payment API", .said = "use Stripe"},
         {.whole = "why is it slow", .said = "why is it slow\nlook at the REFUND job"},
         {.whole = "refinery fund", .said = ""}}};
    const auto finds = [&picker](std::string_view words) {
        while (!picker.query().empty()) {
            (void)picker.key(key(KeyKind::backspace));
        }
        for (const char c : words) {
            (void)picker.key(text_key(static_cast<char32_t>(c)));
        }
        return std::vector<std::size_t>(picker.matches().begin(), picker.matches().end());
    };
    CHECK(finds("payment") == std::vector<std::size_t>{0});
    CHECK(finds("stripe") == std::vector<std::size_t>{0});
    // Word for word in what was typed, before letters that only follow each other in a title.
    CHECK(finds("refund") == std::vector<std::size_t>{1, 2});
    CHECK(finds("slow refund") == std::vector<std::size_t>{1});
    CHECK(finds("srtipe").empty());
    CHECK(finds("").size() == 3);
}

TEST_CASE("ui picker: a /resume row gives up the plan first, then the PRs, never its state",
          "[ui]") {
    const std::vector one{four_sessions().front()};
    bool plan = true;
    bool prs = true;
    bool tokens = true;
    std::size_t title = 30;
    for (std::size_t width = 160; width >= 60; --width) {
        const auto row = resume_rows(one, width).at(0);
        INFO(width << ": " << row);
        // What went stays away, and nothing goes before its turn.
        const auto goes = [&row](bool& there, std::string_view what) {
            CHECK((there || !row.contains(what)));
            there = row.contains(what);
        };
        goes(plan, "101-backups");
        goes(prs, "PRs 2/3");
        goes(tokens, "1.2M tok");
        CHECK((prs || !plan));
        CHECK((tokens || !prs));
        // All of a fact or nothing of it: `PRs 2/` would be a wrong number.
        CHECK(row.contains("PRs") == prs);
        CHECK(row.contains("101") == plan);
        const auto state = row.find("  stopped · 7/12");
        REQUIRE(state != std::string::npos);
        CHECK(row.contains("  /feature backups"));
        CHECK(text::width(row.substr(0, state)) - 14 <= title);
        title = text::width(row.substr(0, state)) - 14;
    }
    CHECK_FALSE(plan);
    CHECK_FALSE(prs);
    CHECK_FALSE(tokens);
    bool progress = true;
    for (std::size_t width = 59; width >= 40; --width) {
        const auto row = resume_rows(one, width).at(0);
        INFO(width << ": " << row);
        CHECK((progress || !row.contains("7/12")));
        progress = row.contains("7/12");
        CHECK(row.contains("/12") == progress);
        CHECK(row.contains("  /feature"));
        CHECK(row.contains("  stopped"));
        CHECK_FALSE(row.contains("tok"));
    }
    CHECK_FALSE(progress);
    // The usual terminal has the PRs.
    CHECK(resume_rows(one, 80).at(0).contains("stopped · 7/12 · 1.2M tok · PRs 2/3"));
}

TEST_CASE("ui picker: a /resume row fits its window, whatever is in it", "[ui]") {
    auto sessions = four_sessions();
    sessions.push_back({.age = 40h,
                        .title = "支払いを新しいAPIへ移す 支払いを新しいAPIへ移す",
                        .status = "stopped: line one\nline two\x1b[2J",
                        .tokens = 999'000'000,
                        .done = 118,
                        .total = 240,
                        .prs_merged = 17,
                        .prs_opened = 23,
                        .plan = "移行\n計画"});
    while (sessions.size() < 12) { // a number of two digits takes a column more
        sessions.push_back(sessions[sessions.size() - 5]);
    }
    for (std::size_t width = 10; width <= 200; ++width) {
        INFO(width);
        const auto rows = resume_rows(sessions, width);
        REQUIRE(rows.size() == sessions.size());
        const Picker picker{"/resume", rows, true};
        const auto shown = picker.render(width, rows.size(), Style{});
        REQUIRE(shown.size() == rows.size() + 1);
        for (std::size_t i = 0; i < rows.size(); ++i) {
            CHECK(text::width(shown[i + 1]) <= width);
            CHECK(shown[i + 1].ends_with(rows[i])); // the picker had nothing to cut
            CHECK(rows[i].find_first_of("\n\x1b") == std::string::npos);
        }
    }
    // A long reason leaves room for how far it got.
    for (const auto& row : resume_rows(sessions, 60)) {
        CHECK((row.contains("done") || row.contains("stopped")));
    }
    CHECK(resume_rows(sessions, 60).at(3).contains(" · 3/9"));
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
