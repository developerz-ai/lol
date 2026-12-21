#include "lol/app/screen_observer.hpp"

#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/app/log.hpp"
#include "lol/app/tool_facts.hpp"
#include "lol/ui/format.hpp"
#include "lol/ui/panel.hpp"
#include "lol/ui/text.hpp"

#include <format>
#include <utility>

namespace lol::app {

void ScreenObserver::on_text(std::string_view agent, std::string_view delta) {
    if (agent != "main") {
        return;
    }
    const std::scoped_lock lock(mutex_);
    markdown_.set_width(screen_.size().cols); // the window may have changed since the last one
    print(markdown_.feed(delta));
    // Only what can fill the preview's rows: the whole open block, at each delta, is O(n²).
    const std::vector<std::string> preview{std::string{
        ui::text::tail_rows(markdown_.pending(), ui::kPreviewMaxRows, screen_.size().cols)}};
    screen_.set_preview(preview);
}

void ScreenObserver::on_tool(std::string_view agent, const provider::ToolCall& call) {
    const std::scoped_lock lock(mutex_);
    if (agent == "main") {
        flush_text();
    } else if (final_commands(call).empty()) {
        return;
    }
    calls_.insert_or_assign({std::string{agent}, call.id}, call);
}

void ScreenObserver::on_tool_result(std::string_view agent, const provider::ToolResult& result) {
    const std::scoped_lock lock(mutex_);
    const auto it = calls_.find({std::string{agent}, result.call_id});
    if (it == calls_.end()) {
        return;
    }
    if (worth_showing(it->second, result)) {
        show_call(agent, it->second, result);
    }
    calls_.erase(it);
}

void ScreenObserver::show_call(std::string_view agent,
                               const provider::ToolCall& call,
                               const provider::ToolResult& result) {
    auto line = tool_line_of(call, result);
    if (agent != "main") {
        line.agent = std::string{agent};
    }
    // What cannot be taken back is worth a second and third row before it is cut.
    const std::size_t rows = final_commands(call).empty() ? 1 : 3;
    print({ui::tool_line(line, rows * screen_.size().cols, style_)});
}

void ScreenObserver::show_stopped(std::string_view agent) {
    for (const auto& [who, call] : calls_) {
        if (who.first == agent && !final_commands(call).empty()) {
            show_call(agent, call, {.call_id = call.id, .content = "stopped", .is_error = true});
        }
    }
    std::erase_if(calls_, [agent](const auto& c) { return c.first.first == agent; });
}

void ScreenObserver::on_agent(std::string_view name,
                              std::string_view /*role*/,
                              agent::AgentPhase state,
                              std::string_view /*model*/,
                              const std::vector<std::string>& /*files*/) {
    if (state != agent::AgentPhase::start) {
        const std::scoped_lock lock(mutex_);
        show_stopped(name);
    }
}

void ScreenObserver::on_judge(const agent::Verdict& verdict) {
    const std::scoped_lock lock(mutex_);
    flush_text();
    std::string line = verdict.met                    ? "✓ judge: met"
                       : verdict.wait.value_or(false) ? "… judge: waits for what still runs"
                                                      : "✗ judge: not met";
    for (const auto& gap : verdict.gaps) {
        line += " · " + ui::text::sanitize(gap);
    }
    print({line});
}

void ScreenObserver::on_mail(std::string_view from, std::string_view to, std::string_view text) {
    const std::scoped_lock lock(mutex_);
    print({std::format("✉ {} → {}: {}",
                       style_.agent(from, ui::text::sanitize(from)),
                       style_.agent(to, ui::text::sanitize(to)),
                       ui::text::sanitize(agent::first_line(text)))});
}

void ScreenObserver::on_park(std::chrono::system_clock::time_point until) {
    const std::scoped_lock lock(mutex_);
    print({std::format("⏸ out of fuel: goes on by itself at {}", ui::show::clock_hm(until))});
}

void ScreenObserver::on_wait(std::string_view provider,
                             std::chrono::system_clock::time_point since,
                             std::string_view why) {
    const std::scoped_lock lock(mutex_);
    print({std::format("⏸ waiting for {} since {} ({}): goes on by itself",
                       provider,
                       ui::show::clock_hm(since),
                       ui::text::sanitize(agent::first_line(why)))});
}

void ScreenObserver::on_wait_over(std::string_view provider, bool answered) {
    if (answered) {
        const std::scoped_lock lock(mutex_);
        print({std::format("▶ {} answers again", provider)});
    }
}

void ScreenObserver::on_restart(std::string_view agent) {
    if (agent != "main") {
        return;
    }
    const std::scoped_lock lock(mutex_);
    flush_text();
    print({"↻ the reply was cut off; asking again"});
}

void ScreenObserver::on_notice(std::string_view text) {
    const std::scoped_lock lock(mutex_);
    print({"  " + ui::text::sanitize(agent::first_line(text))});
}

void ScreenObserver::end_run() {
    const std::scoped_lock lock(mutex_);
    flush_text();
    show_stopped("main");
}

void ScreenObserver::say_all(const std::vector<std::string>& lines) {
    const std::scoped_lock lock(mutex_);
    print(lines);
}

void ScreenObserver::flush_text() {
    print(markdown_.finish());
    screen_.set_preview({});
}

void ScreenObserver::print(const std::vector<std::string>& lines) {
    if (lines.empty()) {
        return;
    }
    if (auto ok = screen_.print(lines); !ok) {
        log::warn("screen: {}", ok.error().message);
    }
}

} // namespace lol::app
