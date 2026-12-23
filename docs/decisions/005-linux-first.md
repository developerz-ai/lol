# 005 — Linux first

Superseded by [022](022-macos-arm64.md): macOS on Apple silicon is a released platform.

**Context.** The owner and the target users run their agents on Linux dev boxes and VPSes. macOS doubles CI, release and portability work (libc++ gaps, kqueue vs inotify, signing) before v1 exists.

**Decision.** v1 targets Linux x86_64 and aarch64 only, as fully static musl binaries. Linux APIs are used directly behind thin wrappers. macOS arm64 is milestone M8.

**Consequences.** Faster v1, simpler CI (one OS), freer use of C++23 library features available in libstdc++ (`std::generator`). The wrappers (process spawn/kill, `ui/terminal`) are where a macOS port lands.

2026-12-14
