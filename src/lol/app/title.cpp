#include "lol/app/title.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace lol::app {

namespace {

std::string eta(std::int64_t seconds) {
    if (seconds < 3600) {
        return std::format("~{}m", std::max<std::int64_t>(1, (seconds + 59) / 60));
    }
    return std::format("~{}h", (seconds + 1799) / 3600);
}

} // namespace

std::string title_text(const TitleState& s) {
    const std::string head = s.repo.empty() ? "lol" : std::format("lol · {}", s.repo);
    switch (s.state) {
    case RunState::done:
        return std::format("✓ {} · done", head);
    case RunState::blocked:
        return std::format("⏸ {} · {}", head, s.reason.empty() ? "blocked" : s.reason);
    case RunState::stopped:
        return std::format("✗ {} · {}", head, s.reason.empty() ? "stopped" : s.reason);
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
    if (s.eta_s) {
        out += " · " + eta(*s.eta_s);
    }
    if (s.prs_left > 0) {
        out += std::format(" · {} PR{}", s.prs_left, s.prs_left == 1 ? "" : "s");
    }
    return out;
}

std::string osc_title(std::string_view text) {
    std::string out = "\x1b]0;";
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        if (u >= 0x20 && u != 0x7f) {
            out += c;
        }
    }
    out += '\a';
    return out;
}

bool rings_bell(RunState from, RunState to) {
    const auto is_final = [](RunState s) {
        return s == RunState::done || s == RunState::blocked || s == RunState::stopped;
    };
    return is_final(to) && from != to;
}

TitleWriter::TitleWriter(Write write, bool enabled) : write_(std::move(write)), enabled_(enabled) {
}

void TitleWriter::update(const TitleState& state) {
    if (!enabled_) {
        return;
    }
    auto text = title_text(state);
    std::string out;
    if (text != last_) {
        out = osc_title(text);
        last_ = std::move(text);
    }
    if (rings_bell(last_state_, state.state)) {
        out += '\a';
    }
    last_state_ = state.state;
    if (!out.empty()) {
        write_(out);
    }
}

void TitleWriter::reset() {
    if (enabled_ && !last_.empty()) {
        write_(osc_title("lol"));
        last_.clear();
    }
}

} // namespace lol::app
