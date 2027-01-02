#pragma once

#include "lol/agent/ports.hpp"
#include "lol/ui/markdown.hpp"
#include "lol/ui/screen.hpp"
#include "lol/ui/style.hpp"

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lol::app {

// Agent events into the scrollback (10-ui § Scrollback): main's text as rendered markdown, and
// the tool calls that failed or changed something. Subagents live in the panel (RunBoard), except
// for the commands of theirs that nothing takes back (final_commands).
class ScreenObserver final : public agent::Observer {
public:
    ScreenObserver(ui::Screen& screen, ui::Style style, std::size_t width)
        : screen_(screen), style_(style), markdown_(width, style) {}

    void on_text(std::string_view agent, std::string_view delta) override;
    void on_lines_below(std::string_view text) override;
    void
    on_usage(std::string_view agent, std::string_view model, const provider::Usage& usage) override;
    void on_tool(std::string_view agent, const provider::ToolCall& call) override;
    void on_tool_result(std::string_view agent, const provider::ToolResult& result) override;
    void on_agent(std::string_view name,
                  std::string_view role,
                  agent::AgentPhase state,
                  std::string_view model,
                  const std::vector<std::string>& files) override;
    void on_judge(const agent::Verdict& verdict) override;
    void on_mail(std::string_view from, std::string_view to, std::string_view text) override;
    void on_park(const provider::Park& park) override;
    void on_wait(std::string_view provider,
                 std::chrono::system_clock::time_point since,
                 std::string_view why) override;
    void on_wait_over(std::string_view provider, bool answered) override;
    void on_queue(std::string_view agent,
                  std::string_view command,
                  const tools::HeavyWait& wait,
                  bool waits) override;
    void on_restart(std::string_view agent) override;
    void on_notice(std::string_view text) override;

    // Has the screen show how main's text goes on: once for each of its frames.
    void show_open();

    // End of a run: whatever text is still open goes to the scrollback, and then the run's `report`
    // unless it is what main said last.
    void end_run(std::string_view report = {});

    // A line of prose, or several, broken between words where the window is narrower.
    void say(std::string_view line);
    // The same for what a LOL_LINK is not told, as of show_all().
    void show(std::string_view line);

    // Rows made for this window, printed together, with nothing of another thread between them.
    void say_all(const std::vector<std::string>& lines);
    // The same for what a LOL_LINK is told in an event of its own, or not at all: a hint for the
    // person at the terminal.
    void show_all(const std::vector<std::string>& lines);

    // `heard` gets what lol says here and no event tells: a text without colours, of one line or of
    // those said together. Before any other thread says something.
    void tell(std::function<void(std::string_view)> heard) { heard_ = std::move(heard); }

private:
    void show_call(std::string_view agent,
                   const provider::ToolCall& call,
                   const provider::ToolResult& result);
    // What of `agent`'s calls has no result, as it was stopped: it may have done its work.
    void show_stopped(std::string_view agent);
    void show_open_locked();
    void flush_text();
    void say_line(std::string_view line);
    // Prose of lol's own for this window: broken between words, the later rows of a line indented;
    // a copy is one line.
    [[nodiscard]] std::string in_rows(std::string_view text) const;
    // One row, whatever the width: only `rest`, plain text, is cut, with its `…`. A head that
    // leaves it no room is cut too, without its colours.
    void say_row(const std::string& head, std::string_view rest);
    void told(std::string_view text) const;
    void print_all(const std::vector<std::string>& lines);
    void print(const std::vector<std::string>& lines, ui::Voice voice = ui::Voice::event);

    std::function<void(std::string_view)> heard_;
    std::mutex mutex_;
    ui::Screen& screen_;
    ui::Style style_;
    ui::MarkdownStream markdown_;
    bool unseen_ = false; // its text went on since the last frame
    bool speaks_ = false; // some of main's open message is printed
    bool ended_ = false;  // a run did: what lol measured of it comes next
    std::string said_;    // by main in its last reply that said anything, or the parts of a cut one
    bool called_ = false; // a call came after it: what main says next is another reply
    std::string judged_;  // the reply the judge read last
    std::map<std::pair<std::string, std::string>, provider::ToolCall> calls_; // by agent and id
};

} // namespace lol::app
