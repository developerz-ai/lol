# Stack

> established by the developerz.ai maintainer agent for the maintainers of this repository from what onboarding read and ran in this repo, then owned by
> its maintainers. Correct it in place; setup never overwrites a page that exists.

C++23, one static binary, Linux x86_64/aarch64 first. Toolchain floor GCC 14+ or Clang 19+ with libstdc++, CMake 3.28+, Ninja, ccache; clang-format and clang-tidy from .clang-format and .clang-tidy. GCC 13 / Clang 18 cannot compile <print> and std::expected here (proved: default GCC 13 fails on <print>). Dependencies are pinned in vcpkg.json: Boost (Asio/Beast/JSON/Process/URL/Regex/Container/Describe), OpenSSL, SQLiteCpp, CLI11, fmt, spdlog tomlplusplus, md4c, mimalloc; Catch2 under the tests feature. M0 uses none of them. Build presets and test setup live in CMakePresets.json. Site uses Bun 1.4.5.
