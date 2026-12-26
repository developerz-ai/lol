#include "lol/app/title.hpp"

#include "lol/ui/format.hpp"
#include "lol/ui/text.hpp"

#include <format>

namespace lol::app {

std::string title_text(const TitleState& s) {
    const std::string head = s.repo.empty() ? "lol" : std::format("lol · {}", s.repo);
    switch (s.state) {
    case RunState::done:
        return std::format("✓ {} · done", head);
    case RunState::blocked:
        return std::format("⏸ {} · {}", head, s.reason.empty() ? "blocked" : s.reason);
    case RunState::stopped:
        return std::format("✗ {} · {}", head, s.reason.empty() ? "stopped" : s.reason);
    case RunState::paused:
        return std::format("⏸ {} · paused", head);
    case RunState::parked:
        return std::format("⏸ {} · {}", head, s.reason);
    case RunState::asking:
        return std::format("? {} · {}", head, s.reason);
    case RunState::idle:
        return head;
    case RunState::working:
        break;
    }
    std::string out = head;
    if (!s.stage.empty() || s.percent) {
        out += " · ";
        out += s.stage.empty() ? "working" : s.stage;
        if (s.percent) {
            out += std::format(" {}%", *s.percent);
        }
    }
    if (s.eta) {
        out += " · " + ui::show::eta(s.eta, s.eta_range);
    }
    if (s.prs_open > 0) {
        out += std::format(" · {} PR{}", s.prs_open, s.prs_open == 1 ? "" : "s");
    }
    if (s.cost_usd) {
        out += " · " + ui::show::money_short(*s.cost_usd, /*about=*/true);
    }
    return out;
}

std::string end_signal(const TitleState& state) {
    const bool waits = state.state == RunState::asking || state.state == RunState::blocked;
    return std::format("\x1b]2;{}\a{}", ui::text::sanitize(title_text(state)), waits ? "\a" : "");
}

bool rings_bell(RunState from, RunState to) {
    const auto wants_eyes = [](RunState s) {
        return s == RunState::done || s == RunState::blocked || s == RunState::stopped ||
               s == RunState::asking;
    };
    return wants_eyes(to) && from != to;
}

} // namespace lol::app
