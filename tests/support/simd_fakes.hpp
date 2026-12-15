#pragma once

// Runs code on one kernel implementation (the scalar reference or a SIMD target) and restores
// the default when it dies, so a failing CHECK never leaves the rest of the suite on scalar.

#include "lol/simd/simd.hpp"

#include <stdexcept>
#include <string>
#include <string_view>

namespace lol::test {

class ScopedImplementation {
public:
    explicit ScopedImplementation(std::string_view name) {
        if (!lol::simd::use_implementation(name)) {
            throw std::invalid_argument("unknown simd implementation: " + std::string{name});
        }
    }

    ScopedImplementation(const ScopedImplementation&) = delete;
    ScopedImplementation& operator=(const ScopedImplementation&) = delete;
    ScopedImplementation(ScopedImplementation&&) = delete;
    ScopedImplementation& operator=(ScopedImplementation&&) = delete;

    ~ScopedImplementation() { lol::simd::use_implementation({}); }
};

} // namespace lol::test
