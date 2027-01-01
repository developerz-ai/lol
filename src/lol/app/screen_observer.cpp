#include "lol/app/screen_observer.hpp"

#include "lol/agent/claims.hpp"
#include "lol/agent/history.hpp"
#include "lol/agent/judge.hpp"
#include "lol/app/log.hpp"
#include "lol/app/observers.hpp"
#include "lol/app/pr_acts.hpp"
#include "lol/app/tool_facts.hpp"
#include "lol/ui/format.hpp"
#include "lol/ui/panel.hpp"
#include "lol/ui/text.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <format>
#include <iterator>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace lol::app {

namespace {

// Without the blanks and empty lines around it.
std::string_view trimmed(std::string_view text) {
    text = text.substr(0, text.find_last_not_of("\n ") + 1);
    return text.substr(std::min(text.find_first_not_of("\n "), text.size()));
}

} // namespace

void ScreenObserver::on_text(std::string_view agent, std::string_view delta) {
    if (agent != "main") {
        return;
    }
    const std::scoped_lock lock(mutex_);
    markdown_.set_width(screen_.size().cols); // the window may have changed since the last one
    if (std::exchange(called_, false)) {
        said_.clear();
    }
    said_ += delta;
    unseen_ = true; // for the next frame, not at each delta: the whole open block is rendered
    if (const auto lines = markdown_.feed(delta); !lines.empty()) {
        const auto voice = std::exchange(speaks_, true) ? ui::Voice::more : ui::Voice::prose;
        show_open_locked(); // first: a finished line never shows beside its preview
        print(lines, voice);
    }
}

void ScreenObserver::on_lines_below(std::string_view text) {
    on_text("main", ui::literal(text));
}

void ScreenObserver::show_open() {
    const std::scoped_lock lock(mutex_);
    if (unseen_) {
        show_open_locked();
    }
}

void ScreenObserver::show_open_locked() {
    unseen_ = false;
    screen_.set_preview(markdown_.preview(), speaks_ ? ui::Voice::more : ui::Voice::prose);
}

void ScreenObserver::on_usage(std::string_view agent,
                              std::string_view /*model*/,
                              const provider::Usage& /*usage*/) {
    if (agent == "main") { // its reply is whole: what others say now stands below it
        const std::scoped_lock lock(mutex_);
        flush_text();
    }
}

void ScreenObserver::on_tool(std::string_view agent, const provider::ToolCall& call) {
    const std::scoped_lock lock(mutex_);
    if (agent == "main") {
        flush_text();
        called_ = true; // a report can come with the call that ticks the last item off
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
    // First, so the line that says `PR #12 opened` leads there too. Another repo's #12 is not ours.
    for (const auto& act : pr_acts(it->second, result)) {
        if (!act.named && act.dir.empty() && act.number > 0) {
            screen_.learn_link(std::format("#{}", act.number), act.url);
        }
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
    judged_ = std::exchange(said_, {});
    if (verdict.met) {
        print({"", style_.paint(ui::Tone::green, "✓") + " judge: met"}); // the run is over
        return;
    }
    const std::string line = verdict.wait.value_or(false)
                                 ? "… judge: waits for what still runs"
                                 : style_.paint(ui::Tone::red, "✗") + " judge: not met";
    if (verdict.gaps.size() < 2) {
        say_line(line +
                 (verdict.gaps.empty() ? "" : " · " + ui::text::sanitize(verdict.gaps.front())));
        return;
    }
    print({line});
    for (const auto& gap : verdict.gaps) { // each can be read alone
        say_line("  · " + ui::text::sanitize(gap));
    }
}

namespace {

// `23608 tok · 6s`, as the model reads it → `23.6k tok · 6s`.
std::string short_tokens(std::string_view cost) {
    std::uint64_t tokens = 0;
    const auto [end, ec] = std::from_chars(cost.data(), cost.data() + cost.size(), tokens);
    if (ec != std::errc{}) {
        return std::string{cost};
    }
    return ui::show::tokens(tokens) + std::string{end, cost.data() + cost.size()};
}

} // namespace

void ScreenObserver::on_mail(std::string_view from, std::string_view to, std::string_view text) {
    const std::scoped_lock lock(mutex_);
    if (const auto report =
            agent::report_mail(text)) { // its end, on one row: what it did before what it cost
        const auto who = (report->finished ? style_.paint(ui::Tone::green, "✓")
                                           : style_.paint(ui::Tone::red, "✗")) +
                         " " + style_.agent(from, ui::text::sanitize(from));
        std::string rest = report->finished ? "" : " stopped early";
        for (const auto& part : {std::string{report->gist}, short_tokens(report->cost)}) {
            rest += part.empty() ? "" : " · " + ui::text::sanitize(part);
        }
        say_row(who, rest);
        return;
    }
    say_row(std::format("✉ {} → {}: ",
                        style_.agent(from, ui::text::sanitize(from)),
                        style_.agent(to, ui::text::sanitize(to))),
            ui::text::sanitize(agent::opening(text, text.size())));
}

void ScreenObserver::on_park(const provider::Park& park) {
    const std::scoped_lock lock(mutex_);
    const auto now = std::chrono::system_clock::now();
    say_line(std::format("⏸ {}. Goes on by itself; a line you type asks again now{}",
                         ui::text::sanitize(out_of_fuel(park, now)),
                         park.until - now < std::chrono::hours{1}
                             ? ""
                             : ", and for another model: Esc, /model, then type on"));
}

void ScreenObserver::on_wait(std::string_view provider,
                             std::chrono::system_clock::time_point since,
                             std::string_view why) {
    const std::scoped_lock lock(mutex_);
    say_line(std::format("⏸ waiting for {} since {} ({}): goes on by itself",
                         provider,
                         ui::show::clock_hm(since),
                         ui::text::sanitize(agent::opening(why))));
}

void ScreenObserver::on_wait_over(std::string_view provider, bool answered) {
    if (answered) {
        const std::scoped_lock lock(mutex_);
        print({std::format("▶ {} answers again", provider)});
    }
}

void ScreenObserver::on_queue(std::string_view agent,
                              std::string_view command,
                              const tools::HeavyWait& wait,
                              bool waits) {
    if (agent == "main" && waits) {
        const std::scoped_lock lock(mutex_);
        say_line("⏸ " + ui::text::sanitize(queue_line(command, wait)));
    }
}

void ScreenObserver::on_restart(std::string_view agent) {
    if (agent != "main") {
        return;
    }
    const std::scoped_lock lock(mutex_);
    flush_text();
    said_.clear();
    print({"↻ the reply was cut off; asking again"});
}

void ScreenObserver::on_notice(std::string_view text) {
    const std::scoped_lock lock(mutex_);
    say_line("  " + ui::text::sanitize(agent::opening(text)));
}

void ScreenObserver::end_run(std::string_view report) {
    const std::scoped_lock lock(mutex_);
    flush_text();
    show_stopped("main");
    const auto words = [](std::string& of) {
        return std::string{trimmed(ui::text::sanitize(std::exchange(of, {})))};
    };
    const auto judged = words(judged_);
    const auto said = words(said_);
    // The last reply is on the screen already, and is the report, or how it starts, most of the
    // time; what lol adds at the report's end came after the verdict. After a judge round the last
    // reply can be the answer to a gap: then the report shows whole.
    // Whole lines only: "Added auth" is not how "Added authentication" starts.
    auto rest = trimmed(report);
    auto voice = ui::Voice::prose;
    if (const auto& start = judged.empty() ? said : judged;
        !start.empty() && (std::string{rest} + "\n").starts_with(start + "\n")) {
        rest.remove_prefix(start.size());
        voice = ui::Voice::event; // lol's own words: one group with the verdict
        if (!judged.empty() && rest.ends_with("\n" + said)) {
            rest.remove_suffix(said.size());
        }
        rest = trimmed(rest);
    }
    auto lines = markdown_.feed(rest);
    std::ranges::move(markdown_.finish(), std::back_inserter(lines));
    print(lines, voice);
    ended_ = true;
}

void ScreenObserver::say(std::string_view line) {
    const std::scoped_lock lock(mutex_);
    print_all({in_rows(line)});
    told(line);
}

void ScreenObserver::show(std::string_view line) {
    const std::scoped_lock lock(mutex_);
    print_all({in_rows(line)});
}

void ScreenObserver::show_all(const std::vector<std::string>& lines) {
    const std::scoped_lock lock(mutex_);
    print_all(lines);
}

void ScreenObserver::print_all(const std::vector<std::string>& lines) {
    // What lol measured of a run stands right under the verdict.
    const bool of_the_end = std::exchange(ended_, false);
    print(lines, lines.size() > 1 && !of_the_end ? ui::Voice::block : ui::Voice::event);
}

void ScreenObserver::say_all(const std::vector<std::string>& lines) {
    std::string text;
    for (const auto& line : lines) {
        text += (text.empty() ? "" : "\n") + line;
    }
    const std::scoped_lock lock(mutex_);
    print_all(lines);
    told(text);
}

void ScreenObserver::told(std::string_view text) const {
    if (heard_ && !text.empty()) {
        heard_(ui::text::strip_ansi(text));
    }
}

void ScreenObserver::flush_text() {
    const auto rest = markdown_.finish();
    unseen_ = false;
    screen_.set_preview({}); // first, as in on_text
    print(rest, std::exchange(speaks_, false) ? ui::Voice::more : ui::Voice::prose);
}

void ScreenObserver::say_line(std::string_view line) {
    print({in_rows(line)});
}

std::string ScreenObserver::in_rows(std::string_view text) const {
    const auto cols = screen_.size().cols;
    std::string out;
    for (const auto part : std::views::split(text, '\n')) {
        const std::string_view line{part};
        out += (line.data() == text.data() ? "" : "\n") +
               (ui::text::width(line) < cols
                    ? std::string{line}
                    : ui::text::soft_rows(ui::text::wrap_line(line, cols - std::min(cols, 1UZ), 4),
                                          cols));
    }
    return out;
}

void ScreenObserver::say_row(const std::string& head, std::string_view rest) {
    const auto cols = screen_.size().cols;
    const auto used = ui::text::width(head);
    told(head + std::string{rest}); // whole: nobody there has this window's width
    print({used < cols ? head + ui::text::truncate(rest, cols - used)
                       : ui::text::truncate(ui::text::strip_ansi(head) + std::string{rest}, cols)});
}

void ScreenObserver::print(const std::vector<std::string>& lines, ui::Voice voice) {
    if (auto ok = screen_.print(lines, voice); !ok) {
        log::warn("screen: {}", ok.error().message);
    }
}

} // namespace lol::app
