// lol's prompt and frame in a real tmux whose windows change their size, at random but the same
// each time: once they rest, what is there is what a clean screen would show.

#include "lol/os/process.hpp"
#include "lol/ui/repl.hpp"
#include "lol/ui/screen.hpp"
#include "lol/ui/terminal.hpp"
#include "lol/ui/text.hpp"

#include "ui_tmux.hpp"
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace lol::ui;
using namespace std::chrono_literals;

namespace {

// Line `n` of the text above the prompt; the longer ones wrap.
std::string line_of(std::size_t n) {
    return std::format(
        "text {} {}", n, std::string(1 + (n * 37 % 170), static_cast<char>('a' + (n % 26))));
}

// A row as wide as the window, with the numbers at its end.
std::string agent_row(std::string_view left, std::string_view right, std::size_t cols) {
    const auto took = text::width(left) + right.size();
    return std::string{left} + std::string(cols > took ? cols - took : 1, ' ') + std::string{right};
}

class Nobody final : public ReplHandler {
public:
    void submit(Input /*input*/) override {}

    void interrupt() override {}

    void key(ReplKey /*key*/) override {}

    [[nodiscard]] std::optional<std::string> recall() override { return std::nullopt; }

    [[nodiscard]] bool busy() const override { return true; }

    [[nodiscard]] bool leaving() const override { return false; }
};

// What runs in a window: lol's own loop around the prompt, `above` lines of text over it, a frame
// with news at each tick and, when it `streams`, more text. Once the file `<name>.stop` is there
// the news end, and `<name>.said` tells how many lines there are. Until it is killed.
int in_window(const std::filesystem::path& name, std::size_t above, bool streams) {
    auto guard = TerminalGuard::install(STDIN_FILENO);
    const auto quiet = RawMode::quiet(STDIN_FILENO);
    if (!guard || !quiet) {
        return 10;
    }
    FdSink out{STDOUT_FILENO};
    Screen screen{out, {.size = terminal_size(STDIN_FILENO).value_or(Size{}), .style = Style{}}};
    if (!screen.open()) {
        return 11;
    }
    std::size_t said = 0;
    const auto say = [&] {
        const std::vector<std::string> line{line_of(++said)};
        return screen.print(line).has_value();
    };
    while (said < above) {
        if (!say()) {
            return 12;
        }
    }
    const std::jthread ticker{[&](const std::stop_token& stop) {
        constexpr std::array kSpin{"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧"};
        bool still = false;
        for (std::size_t t = 0; !stop.stop_requested(); ++t) {
            if (!still && std::filesystem::exists(name.string() + ".stop")) {
                still = true;
                screen.set_preview({});
                std::ofstream{name.string() + ".said"} << said << "\n";
            }
            const auto cols = screen.size().cols;
            const auto* const mark = still ? "=" : kSpin.at(t % kSpin.size());
            const auto news = still ? std::string{"done"} : std::format("{}s {}k", t / 10, t * 7);
            screen.set_frame({std::format("{} goal {}", mark, news),
                              agent_row(std::format("{} agent 1", mark), news, cols),
                              agent_row(std::format("{} agent 2", mark), news, cols)});
            if (streams && !still) { // an open line that grows, then is said, and shorter ones
                const auto next = line_of(said + 1);
                const std::vector<std::string> open{next.substr(0, 1 + (t * 31 % next.size()))};
                screen.set_preview(open);
                if (t % 3 == 2) {
                    screen.set_preview({});
                    if (!say()) {
                        std::_Exit(13);
                    }
                }
            }
            if (!screen.tick(std::chrono::steady_clock::now())) {
                std::_Exit(14);
            }
            std::this_thread::sleep_for(100ms);
        }
    }};
    Nobody handler;
    Pastes pastes;
    auto repl = Repl::create(screen, handler, pastes, {.color = false, .typed = {}});
    return repl && (*repl)->run() ? 0 : 15;
}

constexpr auto* kWindow = "LOL_RESIZE_TEST_WINDOW";

struct Step {
    Size to;
    std::chrono::milliseconds then; // until the next one
};

struct Case {
    std::string name;
    Size size;
    std::size_t above = 30;
    bool streams = false;
    std::vector<Step> steps;

    [[nodiscard]] std::string told() const {
        auto out = std::format("{}: {} × {}, {} lines{}",
                               name,
                               size.cols,
                               size.rows,
                               above,
                               streams ? " and more" : "");
        for (const auto& step : steps) {
            out += std::format(" → {} × {} ({} ms)", step.to.cols, step.to.rows, step.then.count());
        }
        return out;
    }
};

std::vector<Case> cases() {
    std::vector<Case> out{
        // What users saw. tmux tells the first at once and the next ones up to 250 ms later, when
        // rows drawn for 212 columns had wrapped at 133 already ...
        {.name = "narrower", .size = {50, 218}, .steps = {{{50, 212}, 20ms}, {{50, 133}, 0ms}}},
        // ... and of one that comes and goes meanwhile only a signal tells.
        {.name = "and-back",
         .size = {50, 188},
         .steps = {{{50, 212}, 50ms}, {{50, 188}, 50ms}, {{50, 212}, 0ms}}},
        {.name = "lower-and-back",
         .size = {50, 188},
         .above = 60,
         .steps = {{{48, 188}, 50ms}, {{46, 188}, 50ms}, {{48, 188}, 0ms}}},
        // The same terminal on a phone, and at the desk again.
        {.name = "to-the-desk",
         .size = {38, 56},
         .above = 40,
         .streams = true,
         .steps = {{{50, 222}, 0ms}}},
        {.name = "to-the-phone",
         .size = {50, 222},
         .above = 40,
         .streams = true,
         .steps = {{{38, 56}, 0ms}}},
        {.name = "phone-and-back",
         .size = {50, 222},
         .above = 40,
         .streams = true,
         .steps = {{{38, 56}, 900ms}, {{50, 222}, 0ms}}},
    };
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp): the same ones each time
    std::mt19937 rng{20261226};
    const auto one_of = [&rng](const auto& all) { return all.at(rng() % all.size()); };
    constexpr std::array<std::size_t, 9> kCols{45, 56, 80, 100, 133, 160, 188, 212, 222};
    constexpr std::array<std::size_t, 4> kRows{30, 36, 44, 52};
    constexpr std::array kPauses{0ms, 20ms, 60ms, 100ms, 200ms, 260ms, 400ms};
    for (int i = 0; i < 21; ++i) {
        Case c{.name = std::format("w{}", i),
               .size = {one_of(kRows), one_of(kCols)},
               .above = rng() % 2 == 0 ? 30UZ : 90UZ,
               .streams = rng() % 3 == 0,
               .steps = {}};
        const Size end{one_of(kRows), one_of(kCols)};
        if (i % 3 == 0) { // somebody drags the window
            const auto between = [](std::size_t a, std::size_t b, std::size_t k) {
                return (a * (8 - k) + b * k) / 8;
            };
            for (std::size_t k = 1; k <= 8; ++k) {
                c.steps.push_back(
                    {{between(c.size.rows, end.rows, k), between(c.size.cols, end.cols, k)}, 30ms});
            }
        } else {
            for (auto n = 1 + (rng() % 3); n > 0; --n) {
                c.steps.push_back({{one_of(kRows), one_of(kCols)}, one_of(kPauses)});
            }
            if (i % 3 == 1) { // and back
                c.steps.push_back({c.size, 0ms});
            }
        }
        out.push_back(std::move(c));
    }
    return out;
}

// What is there, history and all, with the rows tmux wrapped as one.
std::vector<std::string> shown(const test::Tmux& tmux, const Case& c) {
    std::vector<std::string> out;
    const auto all = tmux.ask("capture-pane -p -J -S - -t " + c.name);
    for (const auto row : text::lines(all)) {
        out.emplace_back(row.substr(0, row.find_last_not_of(' ') + 1));
    }
    while (!out.empty() && out.back().empty()) {
        out.pop_back();
    }
    return out;
}

std::vector<std::string> clean(std::size_t said, std::size_t cols) {
    std::vector<std::string> out;
    for (std::size_t n = 1; n <= said; ++n) {
        out.push_back(line_of(n));
    }
    const auto rule = text::repeat("─", cols);
    out.insert(out.end(), {rule, "❯ hi", rule, "= goal done"});
    out.push_back(agent_row("= agent 1", "done", cols));
    out.push_back(agent_row("= agent 2", "done", cols));
    return out;
}

// All windows at once, each with its own steps: the ones that do not come to show a clean screen.
std::vector<Case> broken_of(const std::vector<Case>& all) {
    using Clock = std::chrono::steady_clock;
    const test::Tmux tmux;
    const auto lol = lol::os::executable();
    REQUIRE(lol.has_value());
    const auto until = [](std::chrono::seconds limit, const auto& done) {
        const auto deadline = Clock::now() + limit;
        while (!done() && Clock::now() < deadline) {
            std::this_thread::sleep_for(50ms);
        }
        return done();
    };
    for (const auto& c : all) {
        tmux.start(c.name,
                   c.size.rows,
                   c.size.cols,
                   std::format("env {}='{}/{} {} {}' '{}' -o /dev/null 'ui resize: in a window'",
                               kWindow,
                               tmux.home(),
                               c.name,
                               c.above,
                               c.streams ? 1 : 0,
                               lol->string()));
    }
    for (const auto& c : all) {
        INFO(c.told());
        REQUIRE(until(
            60s, [&] { return tmux.ask("capture-pane -p -t " + c.name).contains("agent 2"); }));
        tmux.ask(std::format("send-keys -l -t {} hi", c.name));
    }
    std::this_thread::sleep_for(300ms);

    std::vector<std::pair<Clock::time_point, std::string>> plan;
    const auto start = Clock::now();
    for (const auto& c : all) {
        auto at = start;
        for (const auto& step : c.steps) {
            plan.emplace_back(
                at,
                std::format("resize-window -t {} -x {} -y {}", c.name, step.to.cols, step.to.rows));
            at += step.then;
        }
    }
    std::ranges::stable_sort(plan, {}, [](const auto& p) { return p.first; });
    for (auto next = plan.begin(); next != plan.end();) {
        std::this_thread::sleep_until(next->first);
        auto due = std::exchange(next->second, {});
        for (++next; next != plan.end() && next->first <= Clock::now(); ++next) {
            due += " \\; " + next->second;
        }
        REQUIRE(tmux.ask(due).empty()); // tmux only speaks up when a step failed
    }

    std::this_thread::sleep_for(700ms); // they rest, and are drawn
    std::vector<Case> broken;
    for (const auto& c : all) {
        tmux.write(c.name + ".stop", "");
    }
    for (const auto& c : all) {
        std::size_t said = 0;
        const bool right = until(5s, [&] {
            std::ifstream{tmux.home() + "/" + c.name + ".said"} >> said;
            return said > 0 && shown(tmux, c) == clean(said, c.steps.back().to.cols);
        });
        if (!right) {
            broken.push_back(c);
            UNSCOPED_INFO(c.told());
        }
    }
    return broken;
}

} // namespace

TEST_CASE("ui resize: in a window", "[.][ui]") { // run by the next one
    // NOLINTNEXTLINE(concurrency-mt-unsafe): read once, before any thread
    const char* const given = std::getenv(kWindow);
    if (given == nullptr) {
        SKIP("for a window of the resize test");
    }
    std::istringstream in{given};
    std::string name;
    std::size_t above = 0;
    bool streams = false;
    in >> name >> above >> streams;
    CHECK(in_window(name, above, streams) == 0);
}

TEST_CASE("ui resize: whatever a window went through, it shows one live area and all of the text",
          "[ui][slow]") {
    if (!test::has_tmux()) {
        SKIP("tmux not installed");
    }
    const auto all = cases();
    auto broken = broken_of(all);
    const auto first = broken.size();
    if (!broken.empty()) {
        // What was on its way when a window changed can land wrong (00-thesis § Limits), about once
        // in some hundred: that does not come twice.
        broken = broken_of(broken);
    }
    INFO(first << " of " << all.size() << " at first");
    CHECK(broken.size() == 0);
}
