#!/bin/sh
# Builds the release binary for macOS on Apple silicon, used by .github/workflows/release.yml.
#   bin/setup && LOL_VERSION=0.1.0 sh ci/build-macos.sh
# Output: build/dist-macos/lol, stripped and signed ad hoc, `lol --version` checked, and the binary
# with its symbols in lol.debug. Needs Homebrew's llvm@22 (cmake/macos.cmake says why) and Xcode's
# command line tools. VCPKG_ROOT is bin/setup's clone unless it is set.
set -eu
: "${LOL_VERSION:?set LOL_VERSION to the release version, e.g. 0.1.0}"
sh ci/check-version.sh "$LOL_VERSION" # before building for ten minutes

fail() {
    echo "build-macos: $*" >&2
    exit 1
}
llvm=/opt/homebrew/opt/llvm@22
[ -x "$llvm/bin/clang++" ] || fail "no $llvm: brew install llvm@22"
# Match bin/lib.sh's setup path without sourcing Bash code from sh.
if [ -z "${VCPKG_ROOT:-}" ]; then
    case ${XDG_CACHE_HOME:-} in
        /*) VCPKG_ROOT="${XDG_CACHE_HOME%/}/lol-vcpkg" ;;
        *) VCPKG_ROOT="$HOME/.cache/lol-vcpkg" ;;
    esac
fi
export VCPKG_ROOT
[ -x "$VCPKG_ROOT/vcpkg" ] || fail "no vcpkg at $VCPKG_ROOT: run bin/setup"

CC=$llvm/bin/clang CXX=$llvm/bin/clang++ cmake --preset dist-macos -DLOL_VERSION_STRING="$LOL_VERSION"
ccache --zero-stats >/dev/null
cmake --build --preset dist-macos --target lol
ccache --show-stats # few hits on a small change: the cache did not come back

bin=build/dist-macos/lol
# The symbols, kept beside (release.yml keeps them as a workflow artifact): the UUID in both ties a
# crash report to them.
cp "$bin" "$bin.debug"
strip "$bin"
codesign --force --identifier lol --sign - "$bin" # strip broke the linker's; Apple silicon runs no unsigned program
codesign --verify --strict "$bin" || fail "$bin is not validly signed"
# Nothing but what every macOS has: a library of Homebrew's is on no user's machine.
foreign=$(otool -L "$bin" | tail -n +2 | grep -vE '^[[:space:]]+(/usr/lib/|/System/)' || true)
[ -z "$foreign" ] || fail "$bin needs what macOS does not ship: $foreign"
oldest=$(vtool -show-build "$bin" | awk '$1 == "minos" { print $2 }')
want=$(sed -n 's/^set(VCPKG_OSX_DEPLOYMENT_TARGET \(.*\))$/\1/p' ci/triplets/arm64-osx.cmake)
[ "$oldest" = "$want" ] || fail "$bin is for macOS $oldest and newer, want $want"
got=$("$bin" --version)
[ "$got" = "lol $LOL_VERSION" ] || fail "$bin --version printed '$got', want 'lol $LOL_VERSION'"
# An exception thrown and caught in the shipped binary: printing where no write lands throws in main().
rc=0
"$bin" -h 1</dev/null 2>/dev/null || rc=$?
[ "$rc" -eq 1 ] || fail "$bin -h to a closed stdout exited $rc, want 1 (the unwinder is broken)"
ls -l "$bin"
# The size budget is graded on the binary that ships.
size=$(stat -f %z "$bin")
budget=$(jq -r '.binary_mb.budget' bench/budgets.json)
[ "$size" -le $((budget * 1024 * 1024)) ] ||
    fail "$bin is $size bytes, over the $budget MiB budget (bench/budgets.json)"
