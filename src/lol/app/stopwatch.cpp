#include "lol/app/stopwatch.hpp"

#include "lol/agent/history.hpp"

#include <algorithm>
#include <format>

namespace lol::app {

void Stopwatch::Times::add(std::chrono::milliseconds took) {
    least = runs == 0 ? took : std::min(least, took);
    most = std::max(most, took);
    ++runs;
}

void Stopwatch::ended(const EndedCall& call) {
    constexpr std::size_t kMost = 100; // commands
    const auto took = time_of(call.result);
    const auto lone = lone_command(call);
    if (!took || !lone || lone->exit != 0 || call.beside) {
        return;
    }
    auto timed = std::ranges::find(timed_, lone->name, &Timed::command);
    if (timed == timed_.end()) {
        if (edits_ > 0 || timed_.size() == kMost) {
            return; // nobody timed it on the files as they were
        }
        timed = timed_.insert(timed, {.command = lone->name});
    }
    timed->cached = timed->cached || !call.checks.empty();
    if (edits_ > 0 && timed->after.edits != edits_) {
        timed->after = {.edits = edits_};
    }
    (edits_ == 0 ? timed->before : timed->after).add(*took);
}

std::vector<std::string> Stopwatch::rows() const {
    static constexpr std::chrono::seconds kApart{1};
    constexpr std::size_t kNameLength = 80;
    std::vector<std::string> out;
    for (const auto& [command, cached, before, after] : timed_) {
        if (after.runs == 0 || (cached && before.runs < 2)) {
            continue;
        }
        const int times = std::min(before.runs, after.runs) > 1 ? 3 : 10;
        const auto far = [times](const Times& slow, const Times& fast) {
            return slow.least >= fast.most * times && slow.least - fast.most >= kApart;
        };
        const bool faster = far(before, after);
        if (faster || far(after, before)) {
            out.push_back(std::format("{} {} → {}{}",
                                      agent::first_line(command, kNameLength),
                                      in_seconds(faster ? before.least : before.most),
                                      in_seconds(faster ? after.most : after.least),
                                      after.edits == edits_ ? "" : ", before the last change"));
        }
    }
    return out;
}

} // namespace lol::app
