#!/bin/sh
# Builds the release binary: fully static (musl) inside Alpine, used by .github/workflows/release.yml.
#   docker run --rm -v "$PWD:/src" -w /src -e LOL_VERSION=0.1.0 alpine:3.23 sh ci/build-musl.sh
# Output: build/dist-linux/lol, stripped, `lol --version` checked, its symbols in lol.debug, and in
# THIRD-PARTY-NOTICES the licences of what is linked in, all owned by the checkout's owner, whoever
# runs the container.
# vcpkg (pinned to the manifest's baseline) downloads and builds every dependency; set
# VCPKG_BINARY_SOURCES to cache them, CCACHE_DIR to keep lol's own objects (cmake/speed.cmake uses
# ccache when found), and VCPKG_ROOT to keep vcpkg's clone.
set -eu
: "${LOL_VERSION:?set LOL_VERSION to the release version, e.g. 0.1.0}"
sh ci/check-version.sh "$LOL_VERSION" # before building for ten minutes

# Root installs the tools, then hands over to the checkout's owner, who could not delete a build of
# root's. In a rootless container root is that owner already.
if [ "$(id -u)" = 0 ]; then
    apk add --no-cache build-base cmake ninja-build git curl zip unzip tar pkgconf linux-headers \
        perl python3 bash ccache jq file su-exec
    owner=$(stat -c %u:%g .)
    if [ "${owner%:*}" != 0 ]; then
        home=/tmp/build-musl
        mkdir -p "$home" build/dist-linux
        chown "$owner" "$home" build
        chown -R "$owner" build/dist-linux # an earlier run left it root's
        exec su-exec "$owner" env HOME="$home" sh "$0" # su-exec sets HOME=/ for a user it does not know
    fi
fi

export PATH="/usr/lib/ninja-build/bin:$PATH" # where Alpine's ninja-build puts `ninja`
export VCPKG_FORCE_SYSTEM_BINARIES=1 # vcpkg ships no musl or arm64 tool binaries
# release.yml mounts a cached clone here (keyed by the baseline); by hand it is cloned.
export VCPKG_ROOT="${VCPKG_ROOT:-$HOME/vcpkg}"
baseline=$(jq -r '."builtin-baseline"' vcpkg.json)
git config --global --add safe.directory "$VCPKG_ROOT" # a mounted clone may be another user's
# A whole clone, not --filter=blob:none: a partial one fetches the baseline's files from
# github.com in the middle of configure, which once hung for 300 s (issue #127); --depth 1 lacks
# the older port trees vcpkg's version database names. 3 tries of 5 minutes each.
retry() {
    for pause in 10 30 0; do
        timeout 300 "$@" && return 0
        [ "$1" != git ] || [ "$2" != clone ] || rm -rf "$VCPKG_ROOT" # a cut clone is no clone
        sleep "$pause"
    done
    echo "build-musl: failed 3 times: $*" >&2
    return 1
}
if [ ! -d "$VCPKG_ROOT/.git" ]; then
    # release.yml creates the cache's directory empty, and git clones into an empty one. Anything
    # else there is the caller's: never removed (retry's rm -rf only meets this run's own clone).
    if [ -e "$VCPKG_ROOT" ] && [ -n "$(ls -A "$VCPKG_ROOT" 2>/dev/null || echo x)" ]; then
        echo "build-musl: VCPKG_ROOT=$VCPKG_ROOT is not empty and is not a vcpkg clone" >&2
        exit 1
    fi
    retry git clone --quiet https://github.com/microsoft/vcpkg "$VCPKG_ROOT"
fi
git -C "$VCPKG_ROOT" cat-file -e "$baseline^{commit}" 2>/dev/null || retry git -C "$VCPKG_ROOT" fetch --quiet origin
git -C "$VCPKG_ROOT" checkout -q "$baseline"
# The vcpkg tool the baseline asks for, once per baseline: a warm clone reaches no network here.
if [ "$(cat "$VCPKG_ROOT/.lol-bootstrapped" 2>/dev/null)" != "$baseline" ] || [ ! -x "$VCPKG_ROOT/vcpkg" ]; then
    "$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics
    echo "$baseline" >"$VCPKG_ROOT/.lol-bootstrapped"
fi

cmake --preset dist-linux -DLOL_VERSION_STRING="$LOL_VERSION"
# lol only: the kernel bench in this preset is graded elsewhere (bench/run.sh, CI's kernel bench).
ccache --zero-stats >/dev/null
began=$(date +%s)
cmake --build --preset dist-linux --target lol
ccache --show-stats # few hits on a small change: the cache did not come back
# CI saves what this build used and nothing older: with two generations at its limit ccache drops
# objects the running build is about to ask for. By hand the cache may be every other build's too.
[ -z "${CI:-}" ] || ccache --evict-older-than "$(($(date +%s) - began))s"

bin=build/dist-linux/lol
file "$bin" | grep -Eq 'statically linked|static-pie linked' || {
    file "$bin"
    echo "build-musl: $bin is not fully static" >&2
    exit 1
}
# Nothing walks .eh_frame at start (CMakeLists.txt, LOL_FULLY_STATIC): the unwinder has the linker's
# table, and frame_dummy, crtbeginS.o's start-up code, no longer calls __register_frame_info.
start=$(objdump -d --disassemble=frame_dummy "$bin")
if ! readelf -lW "$bin" | grep -q GNU_EH_FRAME || ! echo "$start" | grep -q '<frame_dummy>:' ||
    echo "$start" | grep -q '<__register_frame_info>'; then
    echo "build-musl: $bin registers .eh_frame at start, or has no PT_GNU_EH_FRAME" >&2
    exit 1
fi
# A thread's stack is 8 MiB, as with glibc, where every test runs (CMakeLists.txt): musl's 128 KiB
# ended lol at a page of 165 nested <div>.
readelf -lW "$bin" | grep -Eq 'GNU_STACK.* 0x800000 ' || {
    readelf -lW "$bin" | grep GNU_STACK >&2
    echo "build-musl: $bin gives its threads another stack size than 8 MiB" >&2
    exit 1
}
# musl's own only ever says ENOSYS, and the tests, on glibc, cannot see it: v1.17.0 and before never
# lowered the priority of its daily maintenance (os/process_linux.cpp asks the kernel).
if nm "$bin" | grep -qw sched_setscheduler; then
    echo "build-musl: $bin calls musl's sched_setscheduler, which always fails: use syscall()" >&2
    exit 1
fi
# The symbols, kept beside (release.yml keeps them as a workflow artifact): a crash report's
# addresses map back to functions through the build id, while the shipped binary stays stripped.
objcopy --only-keep-debug "$bin" "$bin.debug"
strip "$bin"
got=$("$bin" --version)
[ "$got" = "lol $LOL_VERSION" ] || {
    echo "build-musl: $bin --version printed '$got', want 'lol $LOL_VERSION'" >&2
    exit 1
}
# An exception thrown and caught in the static binary: printing to a full device throws in main().
rc=0
"$bin" -h >/dev/full 2>/dev/null || rc=$?
[ "$rc" -eq 1 ] || {
    echo "build-musl: $bin -h >/dev/full exited $rc, want 1 (the unwinder is broken)" >&2
    exit 1
}
echo "build-musl: $(uname -m): no .eh_frame registration at start, and a throw is caught without it"
ls -l "$bin"
# musl and GCC's runtime are linked in too, and Alpine installs no licence of theirs: each from the
# source of the version that was linked.
notices=$(mktemp -d)
trap 'rm -rf "$notices"' EXIT
take() { retry curl -fsSL --max-time 60 -o "$notices/$1" "https://$2"; }
musl=$(apk list --installed musl 2>/dev/null | sed -n 's/^musl-\([0-9.]*\)-r.*/\1/p')
alpine=$(cut -d. -f1,2 /etc/alpine-release)
take musl.tar.gz "distfiles.alpinelinux.org/distfiles/v$alpine/musl-$musl.tar.gz" # what Alpine built it from
tar -xzOf "$notices/musl.tar.gz" "musl-$musl/COPYRIGHT" >"$notices/musl"
gcc=$(gcc -dumpfullversion)
take gcc "raw.githubusercontent.com/gcc-mirror/gcc/releases/gcc-$gcc/COPYING.RUNTIME"
take gpl "raw.githubusercontent.com/gcc-mirror/gcc/releases/gcc-$gcc/COPYING3"
sh ci/third-party-notices.sh build/dist-linux "musl $musl=$notices/musl" \
    "libstdc++ and libgcc $gcc, the exception to their licence=$notices/gcc" \
    "libstdc++ and libgcc $gcc, their licence=$notices/gpl" >build/dist-linux/THIRD-PARTY-NOTICES
# The size budget is graded on the binary that ships.
size=$(stat -c %s "$bin")
budget=$(jq -r '.binary_mb.budget' bench/budgets.json)
[ "$size" -le $((budget * 1024 * 1024)) ] || {
    echo "build-musl: $bin is $size bytes, over the $budget MiB budget (bench/budgets.json)" >&2
    exit 1
}
