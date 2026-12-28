#pragma once

#include <csignal>

namespace lol::app {

// Is `sig` ignored now? One that lol was started to ignore (`nohup`, a script's `&`) stays ignored:
// whoever started it so wants it to live through that signal. Ask before a handler takes it over.
[[nodiscard]] inline bool is_ignored(int sig) {
    struct sigaction now{};
    return ::sigaction(sig, nullptr, &now) == 0 && now.sa_handler == SIG_IGN;
}

} // namespace lol::app
