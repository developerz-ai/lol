# 001 — C++23, one static binary

**Context.** Every competing agent ships on Node, Bun, Python or Go with a runtime and a cold start. lol is run dozens of times a day across many repos and boxes.

**Decision.** Modern C++23 (GCC 14+/Clang 19+), CMake + Ninja, Boost where it is the best option, a short list of single-purpose libraries fetched by vcpkg. Released as one fully static (musl) binary per Linux arch; macOS since v1.4 ([022](022-macos-arm64.md)). Stack details: [../idea/12-architecture.md](../idea/12-architecture.md).

**Consequences.** ms startup, no install step beyond one file, self-update by rename. Cost: slower iteration than a scripting language, which the agent writing it absorbs; a strict compiler, sanitizers and tests are the gate.

2026-12-14
