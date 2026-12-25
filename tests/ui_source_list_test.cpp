#include "lol/ui/picker.hpp"
#include "lol/ui/source_list.hpp"
#include "lol/ui/text.hpp"

#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace lol::ui;
using test::key;
using test::text_key;

namespace {

using V = std::vector<std::string>;

constexpr std::string_view kSub = "subscription";
constexpr std::string_view kApi = "metered";

struct Whose {
    std::string_view profile;
    std::string_view source;
    std::string_view name;
    std::string_view billing;
};

constexpr Whose kChatGpt{"work", "openai-oauth", "ChatGPT", kSub};
constexpr Whose kZai{"work", "zai", "z.ai", kSub};
constexpr Whose kOpenRouter{"work", "openrouter", "OpenRouter", kApi};
constexpr Whose kKilo{"work", "kilo", "Kilo", "free"};
constexpr Whose kHomeClaude{"home", "anthropic-oauth", "Claude", kSub};
constexpr Whose kHomeZai{"home", "zai", "z.ai", kSub};

ModelChoice model(const Whose& of, std::string_view id, std::optional<double> intel = {}) {
    return {.profile = std::string{of.profile},
            .provider = std::string{of.profile} + ".router",
            .model = std::string{id},
            .source = std::string{of.source},
            .name = std::string{of.name},
            .billing = std::string{of.billing},
            .family = std::string{id.substr(0, id.find('-'))},
            .context = 200'000,
            .intel = intel};
}

Source source(const Whose& of, std::string_view state, bool idle = false) {
    return {.profile = std::string{of.profile},
            .provider = std::string{of.profile} + ".router",
            .id = std::string{of.source},
            .name = std::string{of.name},
            .billing = std::string{of.billing},
            .state = std::string{state},
            .idle = idle};
}

std::vector<ModelChoice> models() {
    std::vector<ModelChoice> out{model(kKilo, "glm-5.3:free"),
                                 model(kOpenRouter, "hy4-flash", 150),
                                 model(kZai, "glm-5.4", 157),
                                 model(kChatGpt, "gpt-6.2-sol", 168),
                                 model(kChatGpt, "gpt-6.3-astra", 175),
                                 model(kHomeClaude, "claude-opus-5.6", 175),
                                 model(kHomeZai, "glm-5.4", 157)};
    out[2].current = true;
    return out;
}

std::vector<Source> states() {
    return {source(kOpenRouter, "$185 of $200 left, resets 1 Jan"),
            source(kChatGpt, "2 of 2 ready · week 53% used, resets Sun 00:01"),
            source(kZai, "ready"),
            source({"work", "anthropic-oauth", "Claude", kSub}, "needs login", true),
            source(kKilo, "ready"),
            source(kHomeClaude, "5 of 7 ready · 2 need login · week 58% used"),
            source({"home", "kimi", "Kimi", kSub}, "disabled", true)};
}

ModelPicker picker() {
    return {models(), states()};
}

V screen(const ModelPicker& picker, std::size_t width = 100, std::size_t rows = 40) {
    return picker.render(width, rows, Style{});
}

void type(ModelPicker& picker, std::string_view words) {
    for (const char c : words) {
        REQUIRE(picker.key(text_key(static_cast<char32_t>(c))) == FormState::open);
    }
}

std::string marked(const V& rows) {
    const auto at = std::ranges::find_if(rows, [](const auto& l) { return l.starts_with(" ▸ "); });
    return at == rows.end() ? std::string{} : *at;
}

} // namespace

TEST_CASE("ui source list: nothing listed is nothing to draw, a source without a word is left out",
          "[ui]") {
    const SourceList none{{}, {}};
    CHECK(none.rows().empty());
    CHECK(none.current() == 0);
    CHECK(none.render("head", 0, 80, 10, Style{}) == V{"head"});
    const std::vector<Source> silent{source(kZai, "")};
    CHECK(SourceList{{}, silent}.rows().empty());
}

TEST_CASE("ui source list: whose accounts there are, what is paid for first", "[ui]") {
    const auto rows = screen(picker());
    CHECK(rows.front() ==
          " /model  ❯" + std::string(52, ' ') + "Enter: its models · type: search all 7");
    CHECK(V(rows.begin() + 1, rows.end()) ==
          V{"   subscriptions",
            "     ChatGPT      work   2 of 2 ready · week 53% used, resets Sun 00:01",
            " ▸ ✓ z.ai         work   ready",
            "     Claude       home   5 of 7 ready · 2 need login · week 58% used",
            "     z.ai         home",
            "     Claude       work   needs login",
            "     Kimi         home   disabled",
            "   API",
            "     OpenRouter   work   $185 of $200 left, resets 1 Jan",
            "   free",
            "     Kilo         work   ready"});
}

TEST_CASE("ui source list: a router that gave no list is a row that says why", "[ui]") {
    // Failure first: with the keys of both routers unset, `/model` opened on OpenRouter's models,
    // and what was wrong stood in the lines above it.
    const Whose own{"env", "openrouter", "OpenRouter", kApi};
    auto gone = source({"work", "router", "work.router", ""}, "key $WORK_KEY is not set");
    gone.cut_off = true;
    gone.fix = "export WORK_KEY=… (a key that works), or: lol connect https://r.example work";
    auto using_it = model(own, "acme/one");
    using_it.current = true;
    ModelPicker p{{using_it}, {source(own, "$41 of $50 left"), gone}};
    CHECK(screen(p) == V{" /model  ❯                                                    Enter: its "
                         "models · type: search all 1",
                         "   API",
                         " ▸ ✓ OpenRouter    env    $41 of $50 left",
                         "   not connected",
                         "     work.router   work   key $WORK_KEY is not set"});
    p.key(key(KeyKind::down));
    CHECK(p.key(key(KeyKind::enter)) == FormState::open);
    CHECK(
        screen(p) ==
        V{" /model · work · work.router  ❯ ",
          "   key $WORK_KEY is not set",
          "   fix: export WORK_KEY=… (a key that works), or: lol connect https://r.example work"});
    for (std::size_t rows = 1; rows < 6; ++rows) { // however narrow, never more than there is room
        CHECK(screen(p, 24, rows).size() <= rows + 1);
    }
    CHECK(p.key(key(KeyKind::esc)) == FormState::open);
}

TEST_CASE("ui source list: one that lists nothing but serves takes a name", "[ui]") {
    ModelPicker p{{model(kZai, "glm-5.4")}, {source(kOpenRouter, "$168 of $200 left")}};
    p.key(key(KeyKind::down));
    p.key(key(KeyKind::enter));
    CHECK(screen(p).back() ==
          "   it lists none · one you know by name: /model work.router/<model>");
}

TEST_CASE("ui source list: one that serves nothing now is dim, also without colour it says why",
          "[ui]") {
    const auto rows = picker().render(100, 40, Style{.color = true});
    CHECK(rows.at(6).starts_with("     \x1b[2mClaude\x1b[22m"));
    CHECK(rows.at(2).starts_with("     ChatGPT "));
    auto plain = rows;
    std::ranges::transform(plain, plain.begin(), [](const auto& l) { return text::strip_ansi(l); });
    CHECK(plain == screen(picker()));
}

TEST_CASE("ui source list: a source is paid as most of its models are", "[ui]") {
    // A router's account is metered though nearly all it serves is given away.
    auto all = std::vector{model(kKilo, "a"), model(kKilo, "b"), model(kKilo, "c")};
    all[0].billing = kApi;
    auto said = std::vector{source(kKilo, "ready")};
    said[0].billing = kApi;
    CHECK(SourceList{all, said}.rows()[0].billing == "free");
    all.pop_back(); // as many of each
    CHECK(SourceList{all, said}.rows()[0].billing == kApi);
    CHECK(SourceList{{}, said}.rows()[0].billing == kApi);
}

TEST_CASE("ui model picker: Enter opens a source, Esc comes back to it, then leaves", "[ui]") {
    auto p = picker();
    p.key(key(KeyKind::up)); // ChatGPT
    CHECK(p.key(key(KeyKind::enter)) == FormState::open);
    auto rows = screen(p);
    CHECK(rows.front().starts_with(" /model · work · ChatGPT  ❯"));
    CHECK(rows.at(2) ==
          "   subscription · ChatGPT · 2 of 2 ready · week 53% used, resets Sun 00:01");
    CHECK(rows.size() == 5); // its models alone
    type(p, "glm");          // is not among them
    CHECK(screen(p).back() == "   no match");

    CHECK(p.key(key(KeyKind::esc)) == FormState::open);
    CHECK(marked(screen(p)).starts_with(" ▸   ChatGPT"));
    p.key(key(KeyKind::enter));
    p.key(key(KeyKind::down));
    CHECK(p.key(key(KeyKind::enter)) == FormState::done);
    CHECK(models().at(p.picked().value_or(0)).model == "gpt-6.2-sol");

    auto left = picker();
    CHECK(left.key(key(KeyKind::esc)) == FormState::cancelled);
    CHECK_FALSE(left.picked().has_value());
    auto quit = picker();
    quit.key(key(KeyKind::enter));
    CHECK(quit.key(key(KeyKind::ctrl_c)) == FormState::cancelled); // from the models as well
}

TEST_CASE("ui model picker: a source without a model now opens and says why", "[ui]") {
    auto p = picker();
    for (int n = 0; n < 3; ++n) {
        p.key(key(KeyKind::down));
    }
    CHECK(marked(screen(p)) == " ▸   Claude       work   needs login");
    CHECK(p.key(key(KeyKind::enter)) == FormState::open);
    CHECK(screen(p) == V{" /model · work · Claude  ❯ ", "   no models now · needs login"});
    CHECK(p.key(key(KeyKind::enter)) == FormState::open); // nothing to pick
    CHECK(p.key(key(KeyKind::esc)) == FormState::open);
    CHECK(marked(screen(p)).contains("Claude"));
}

TEST_CASE("ui model picker: typing searches every profile, deleting it brings the sources back",
          "[ui]") {
    auto p = picker();
    p.key(key(KeyKind::up));
    type(p, "glm");
    auto rows = screen(p);
    CHECK(rows.front().starts_with(" /model  ❯ glm"));
    CHECK(rows.at(2) == "   work · subscription · z.ai · ready"); // of equals the profile in use
    CHECK(rows.at(4) == "   home · subscription · z.ai");
    CHECK(rows.at(6) == "   work · free · Kilo · ready");
    p.key(key(KeyKind::down));
    CHECK(p.key(key(KeyKind::enter)) == FormState::done);
    const auto all = models();
    CHECK(all.at(p.picked().value_or(0)).provider == "home.router");

    auto q = picker();
    q.key(key(KeyKind::up));
    type(q, "xy");
    CHECK(screen(q).back() == "   no match");
    q.key(key(KeyKind::backspace));
    CHECK(q.key(key(KeyKind::backspace)) == FormState::open);
    CHECK(marked(screen(q)).starts_with(" ▸   ChatGPT")); // where the mark was
    type(q, "g");
    CHECK(q.key(key(KeyKind::esc)) == FormState::cancelled); // still the first level
}

TEST_CASE("ui model picker: a source is found by its name, its id and its profile", "[ui]") {
    const auto found = [](std::string_view words) {
        auto p = picker();
        type(p, words);
        V out;
        for (const auto& row : screen(p)) {
            if (row.contains(" gpt-") || row.contains(" claude-") || row.contains(" glm-")) {
                out.push_back(row.substr(0, row.find("   200k")));
            }
        }
        return out.size();
    };
    CHECK(found("chatgpt") == 2);
    CHECK(found("openai-oauth") == 2);
    CHECK(found("z.ai") == 2);
    CHECK(found("zai home") == 1);
    CHECK(found("home") == 2);
}

TEST_CASE("ui model picker: with one source in all its models show at once", "[ui]") {
    const Whose own{"default", "zai", "", ""};
    ModelPicker p{{model(own, "glm-5"), model(own, "glm-5.4", 157)}, {}};
    CHECK(screen(p).front().starts_with(" /model · zai  ❯"));
    CHECK(screen(p).at(2) == "   zai"); // a provider that is no gateway: its own name
    type(p, "5.4");
    CHECK(p.key(key(KeyKind::enter)) == FormState::done);
    CHECK(p.picked() == 1U);
    ModelPicker q{{model(own, "glm-5")}, {}};
    CHECK(q.key(key(KeyKind::esc)) == FormState::cancelled); // nothing to go back to
}

TEST_CASE("ui model picker: a long title leaves room for what is typed", "[ui]") {
    // Failure first: at 40 columns the title took the row, and nothing typed was to be seen.
    const Whose far{"personal", "anthropic-oauth", "Claude (router-at-home)", kSub};
    ModelPicker p{{model(far, "claude-opus-5.6"), model(kZai, "glm-5.4")}, {}};
    p.key(key(KeyKind::enter));
    CHECK(screen(p, 60).front().starts_with(" /model · personal · Claude (router-at-…  ❯"));
    type(p, "opus");
    for (std::size_t width = 20; width <= 120; ++width) {
        INFO(width);
        CHECK(screen(p, width).front().contains("  ❯ opus"));
        CHECK(text::width(screen(p, width).front()) <= width);
    }
    CHECK(screen(p, 40).front() == " /model · personal…  ❯ opus");
    CHECK(
        screen(p, 80).front().starts_with(" /model · personal · Claude (router-at-home)  ❯ opus"));
}

TEST_CASE("ui model picker: one profile needs no column", "[ui]") {
    ModelPicker p{{model(kZai, "glm-5.4"), model(kChatGpt, "gpt-6.2-sol")}, {}};
    CHECK(screen(p).at(1) == "   subscriptions");
    CHECK(screen(p).at(2) == " ▸   ChatGPT");
    p.key(key(KeyKind::enter));
    CHECK(screen(p).front().starts_with(" /model · ChatGPT  ❯"));
    type(p, "gpt");
    CHECK(screen(p).at(2) == "   subscription · ChatGPT");
}

TEST_CASE("ui source list: the marked row stays in view, what is cut off is named", "[ui]") {
    for (const std::size_t room : {1UZ, 2UZ, 3UZ, 5UZ, 8UZ}) {
        auto p = picker();
        for (std::size_t n = 0; n < 12; ++n) {
            const auto rows = screen(p, 100, room);
            INFO(room << " rows, " << n << " down");
            CHECK(rows.size() <= room + 1);
            CHECK_FALSE(marked(rows).empty());
            CHECK((room == 1 || rows.at(1) == "   subscriptions" || rows.at(1) == "   API" ||
                   rows.at(1) == "   free"));
            p.key(key(KeyKind::down));
        }
        CHECK(marked(screen(p, 100, room)).contains("Kilo")); // the last one
    }
    CHECK(screen(picker(), 100, 6).back() == "   ↓ 4 more: Claude, Kimi, OpenRouter, Kilo");
}

TEST_CASE("ui source list: when narrow whose it is stays, of how it stands what fits", "[ui]") {
    CHECK(screen(picker(), 60).at(9) == "     OpenRouter   work   $185 of $200 left, resets 1 Jan");
    CHECK(screen(picker(), 60).at(2) == "     ChatGPT      work   2 of 2 ready · week 53% used");
    CHECK(screen(picker(), 50).at(9) == "     OpenRouter   work   $185 of $200 left");
    CHECK(screen(picker(), 40).at(4) == "     Claude       home   5 of 7 ready");
    // No room for both: how it stands.
    CHECK(screen(picker(), 34).at(6) == "     Claude       needs login");
}

TEST_CASE("ui source list: no row is wider than the terminal, nor drives it", "[ui]") {
    auto all = models();
    auto said = states();
    const Whose evil{"pro\x1b[2Jfile", "e\x1b]2;x\avil\n", "", "pre\npaid"};
    all.push_back(model(evil, "x"));
    said.push_back(source(evil, "\x1b[2Jcooling\nuntil 13:13"));
    const Whose wide{"home", "w", "日本語日本語日本語日本語日本語日本語日本語", kSub};
    all.push_back(model(wide, "y"));
    for (std::size_t width = 20; width <= 160; ++width) {
        for (const auto& row : ModelPicker{all, said}.render(width, 40, Style{.color = true})) {
            INFO(width << ": " << test::visible(row));
            CHECK(text::width(row) <= width);
            CHECK_FALSE(row.contains("\x1b[2J"));
            CHECK_FALSE(row.contains("\x1b]"));
            CHECK(row.find_first_of("\r\n\a") == std::string::npos);
        }
    }
}

TEST_CASE("ui model picker: on a screen, with keys typed ahead of it", "[ui]") {
    test::VtSink sink{16, 80};
    Screen on{sink, {.size = {.rows = 16, .cols = 80}, .style = {}, .sync = false}};
    REQUIRE(on.open(1));
    const auto all = models();
    // In one read: open ChatGPT, then the better of its models.
    test::ScriptedKeys keys{{{key(KeyKind::up), key(KeyKind::enter), key(KeyKind::enter)}}};
    const auto picked = run_model_picker(on, keys, all, states(), Style{});
    REQUIRE(picked.has_value());
    CHECK(picked->model == "gpt-6.3-astra");
    CHECK(picked->provider == "work.router");

    test::ScriptedKeys leaves{{{key(KeyKind::enter)}, {key(KeyKind::esc)}, {key(KeyKind::esc)}}};
    const auto left = run_model_picker(on, leaves, all, states(), Style{});
    REQUIRE_FALSE(left.has_value());
    CHECK(left.error().code == Code::cancelled);

    test::ScriptedKeys none{{}};
    const auto empty = run_model_picker(on, none, {}, {}, Style{});
    REQUIRE_FALSE(empty.has_value());
    CHECK(empty.error().code == Code::invalid);
}
