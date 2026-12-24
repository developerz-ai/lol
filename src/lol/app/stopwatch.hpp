#pragma once

#include "lol/app/ended_call.hpp"

#include <chrono>
#include <cstddef>
#include <string>
#include <vector>

namespace lol::app {

// The same command before the run's first edit and after its last one: `python3 report.py 34 s →
// 0.2 s`. A row stands only where nothing else explains it: the command passed each time, alone on
// its line and in the checkout, and every time before is far from every time after. A busy machine
// makes one run several times slower, hardly ten times, and hardly all the runs on one side of an
// edit: so ten times apart when either side has one run, three when both have more, and always a
// second at least. A test or a build is quicker the second time by itself (caches), so it has to
// have been timed twice before the edit. Not thread-safe.
class Stopwatch {
public:
    void ended(const EndedCall& call);

    // A file of the work was changed.
    void edited() { ++edits_; }

    // In the order the commands first ran. The numbers are the two that lie closest.
    [[nodiscard]] std::vector<std::string> rows() const;

private:
    struct Times {
        std::chrono::milliseconds least{};
        std::chrono::milliseconds most{};
        int runs = 0;
        std::size_t edits = 0; // made before them

        void add(std::chrono::milliseconds took);
    };

    struct Timed {
        std::string command;
        bool cached = false; // a test or a build
        Times before{};      // the first edit
        Times after{};       // the last edit it ran behind
    };

    std::vector<Timed> timed_;
    std::size_t edits_ = 0;
};

} // namespace lol::app
