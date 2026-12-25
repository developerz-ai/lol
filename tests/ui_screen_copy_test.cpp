// What a user copies with the mouse, from a real terminal: a tmux server of the test's own shows
// what lol wrote, and tmux copies it (docs/idea/10-ui.md § Scrollback).

#include "lol/ui/markdown.hpp"
#include "lol/ui/screen.hpp"
#include "lol/ui/text.hpp"

#include "support/temp_dir.hpp"
#include "support/ui_fakes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <format>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace lol::ui;
using namespace std::chrono_literals;

namespace {

// What a shell line prints.
std::string run(const std::string& command) {
    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> pipe{::popen(command.c_str(), "r"),
                                                               ::pclose};
    REQUIRE(pipe);
    std::string out;
    std::array<char, 4096> buf{};
    while (const auto n = std::fread(buf.data(), 1, buf.size(), pipe.get())) {
        out.append(buf.data(), n);
    }
    return out;
}

// A tmux server with one window of 80 × 24: its socket is in the test's own directory, no
// configuration is read, and it ends with the object.
class Tmux {
public:
    // It gets `shown`, then `steps` in turn until the end.
    Tmux(std::string_view shown, const std::array<std::string, 2>& steps) {
        write("shown", shown);
        write("step0", steps[0]);
        write("step1", steps[1]);
        write("pane.sh",
              std::format("cd '{}'\nstty raw -echo\ncat shown\n"
                          "while :; do cat step0; sleep 0.03; cat step1; sleep 0.03; done\n",
                          home()));
        run(std::format("env -u TMUX TMUX_TMPDIR='{0}' SHELL=/bin/sh LC_ALL=C.UTF-8 "
                        "TERM=xterm-256color tmux -u -L lol-copy-test -f /dev/null "
                        "new-session -d -s t -x 80 -y 24 \"sh '{0}/pane.sh'\"",
                        home()));
    }

    Tmux(const Tmux&) = delete;
    Tmux& operator=(const Tmux&) = delete;
    Tmux(Tmux&&) = delete;
    Tmux& operator=(Tmux&&) = delete;

    ~Tmux() { ask("kill-server"); }

    // The rows of the history and the window, once `last` is in one of them.
    [[nodiscard]] std::vector<std::string> rows(std::string_view last) const {
        std::string all;
        const auto deadline = std::chrono::steady_clock::now() + 20s;
        while (!all.contains(last) && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(20ms);
            all = ask("capture-pane -p -t t -S -");
        }
        REQUIRE(all.contains(last));
        std::vector<std::string> out;
        for (const auto row : text::lines(all)) {
            out.emplace_back(row);
        }
        return out;
    }

    // The mouse goes over rows `first` to `last`: what is in the buffer then.
    [[nodiscard]] std::string copy(std::size_t first, std::size_t last) const {
        const auto key = [](std::string_view command, std::size_t times = 1) {
            return times == 0 ? std::string{}
                              : std::format("send-keys -t t -N {} -X {} \\; ", times, command);
        };
        ask("copy-mode -t t \\; " + key("history-top") + key("start-of-line") +
            key("cursor-down", first) + key("begin-selection") + key("cursor-down", last - first) +
            key("end-of-line") + key("copy-selection") + key("cancel"));
        auto out = ask("show-buffer");
        // It went behind the last character: tmux has the end of that line too.
        out.resize(out.size() - (out.ends_with('\n') ? 1 : 0));
        return out;
    }

private:
    void write(std::string_view name, std::string_view bytes) const {
        std::ofstream{dir_ / name, std::ios::binary} << bytes;
    }

    [[nodiscard]] std::string home() const { return dir_.path().string(); }

    std::string ask(const std::string& command) const {
        return run(std::format(
            "TMUX_TMPDIR='{}' LC_ALL=C.UTF-8 tmux -u -L lol-copy-test {} 2>&1", home(), command));
    }

    lol::test::TempDir dir_;
};

// `s` with each run of blanks as one: a row's end is filled with them.
std::string words(std::string_view s) {
    std::string out;
    for (const char c : s) {
        if (c != ' ' || !out.ends_with(' ')) {
            out += c;
        }
    }
    return out;
}

std::size_t row_of(const std::vector<std::string>& rows, std::string_view start) {
    const auto it =
        std::ranges::find_if(rows, [start](const auto& row) { return row.starts_with(start); });
    REQUIRE(it != rows.end());
    return static_cast<std::size_t>(it - rows.begin());
}

} // namespace

TEST_CASE("ui screen: what the mouse copies in tmux is what was written", "[ui][slow]") {
    if (run("command -v tmux").empty()) {
        SKIP("tmux not installed");
    }
    const std::string sentence =
        "The parser is fine, the fix is small: run cmake --build build --target lol_tests -j 8 "
        "and read src/lol/ui/screen.cpp again, as its second half changed too.";
    const std::string item = "First the long one, which takes two rows of a window of 80 columns, "
                             "as most of them do in a report.";
    const std::string url = "https://example.com/" + std::string(100, 'x');
    const std::string code = "if make -j 8; then\n    echo \"two  blanks\" && ls -l \\\n"
                             "        --sort=size\nfi # " +
                             std::string(90, 'y');
    auto reply = sentence + "\n\n- " + item + "\n- second\n\n```sh\n" + code + "\n```\n\nSee " +
                 url + " for more.\n";
    reply.insert(reply.find("cmake"), "`"); // `cmake … 8`
    reply.insert(reply.find(" and read"), "`");

    const Style style{.color = true};
    test::VtSink sink{24, 80};
    const std::array frames{
        std::vector<std::string>{" lol \u00b7 build \u00b7 7s",
                                 style.paint(Tone::green, " ⠋") + " worker:a  edit a.cpp   7s",
                                 std::string(80, 'q')},
        std::vector<std::string>{" lol \u00b7 build \u00b7 8s",
                                 style.paint(Tone::green, " ⠙") + " worker:a  edit a.cpp   8s",
                                 std::string(80, 'q')}};
    std::string shown;
    std::array<std::string, 2> steps; // to the other frame and back
    {
        Screen screen{sink, {.size = {.rows = 24, .cols = 80}, .style = style, .asks = false}};
        REQUIRE(screen.open(1));
        screen.set_frame(frames[0]);
        REQUIRE(screen.paint_now());
        MarkdownStream stream{80, style};
        for (std::size_t i = 0; i < reply.size(); i += 9) {
            const auto lines = stream.feed(std::string_view{reply}.substr(i, 9));
            screen.set_preview(std::vector<std::string>{std::string{stream.pending()}});
            REQUIRE(screen.print(lines));
            REQUIRE(screen.paint_now());
        }
        screen.set_preview({});
        REQUIRE(screen.print(stream.finish()));
        shown = sink.bytes();
        for (std::size_t i = 0; i < steps.size(); ++i) {
            const auto from = sink.bytes().size();
            screen.set_frame(frames.at(1 - i));
            REQUIRE(screen.paint_now());
            steps.at(i) = sink.bytes().substr(from);
            CHECK(steps.at(i).size() < 150);
        }
    }

    const Tmux tmux{shown, steps};
    const auto rows = tmux.rows("for more.");

    // From the row that starts so to the next blank one, or the live area.
    const auto copy = [&](std::string_view start) {
        const auto first = row_of(rows, start);
        auto last = first;
        while (!rows.at(last + 1).empty() && !rows[last + 1].starts_with("─")) {
            ++last;
        }
        return tmux.copy(first, last);
    };
    CHECK(words(copy("The parser")) == sentence);
    CHECK(words(copy("• First")) == "• " + item + "\n• second");
    CHECK(copy("if make") == code); // byte for byte, and its last line takes two rows
    CHECK(words(copy("See")) == "See " + url + " for more.");

    // The live rows, while they are drawn again and again.
    const auto live = row_of(rows, " lol");
    for (int i = 0; i < 5; ++i) {
        const auto got = tmux.copy(live, live + 2);
        const auto is = [&](const std::vector<std::string>& frame) {
            return got == frame[0] + "\n" + text::strip_ansi(frame[1]) + "\n" + frame[2];
        };
        INFO(got);
        CHECK((is(frames[0]) || is(frames[1])));
    }
}
