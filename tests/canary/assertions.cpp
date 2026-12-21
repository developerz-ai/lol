// Proves the sanitizer presets build with _GLIBCXX_ASSERTIONS: dereferencing an empty optional
// must stop with libstdc++'s assertion, not read garbage. ctest expects the report.
#include <csignal>
#include <cstdlib>
#include <optional>

namespace {
// ctest counts a signal as a failure whatever the output says: the abort becomes an exit.
extern "C" void exit_on_abort(int /*signal*/) {
    std::_Exit(EXIT_FAILURE);
}
} // namespace

int main(int argc, char** /*argv*/) {
    std::signal(SIGABRT, exit_on_abort);
    std::optional<int> empty;
    if (argc > 1) {
        empty = argc; // engaged only with an argument: unknown to the optimizer
    }
    return *empty; // NOLINT(bugprone-unchecked-optional-access): the unchecked read is the test
}
