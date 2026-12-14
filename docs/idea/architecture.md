# Architecture

> established by the developerz.ai maintainer agent for the maintainers of this repository from what onboarding read and ran in this repo, then owned by
> its maintainers. Correct it in place; setup never overwrites a page that exists.

Spec: docs/idea/12-architecture.md. Modules planned under src/lol/: net, provider, config, store, agent, tools, guards, ui, update. Dependency rule: `ui` -> `agent` -> `tools`/`provider` -> `net`/`store`/`config`; nothing below `agent` knows the UI. M0 only has src/main.cpp and src/lol/cli.* plus tests/cli_test.cpp. Concurrency: Boost.Asio C++20 coroutines, one strand per agent, cancellation_signal per turn. Memory rules: arena per turn, RAII everything, zero-copy SSE, bounded tool output, std::expected on hot paths. Build uses CMakePresets.json (debug/release/asan Ninja presets) and vcpkg.json pinned baseline; M0 builds without deps. Rod: docs/research/cpp-stack.md holds the full stack research.
