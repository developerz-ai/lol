#!/bin/sh
# Builds the release binary: fully static (musl) inside Alpine, used by .github/workflows/release.yml.
#   docker run --rm -v "$PWD:/src" -w /src -e LOL_VERSION=0.1.0 alpine:3.23 sh ci/build-musl.sh
# Output: build/dist-linux/lol, stripped, `lol --version` checked. vcpkg (pinned to the
# manifest's baseline) downloads and builds every dependency; set VCPKG_BINARY_SOURCES to cache
# them, and CCACHE_DIR to keep lol's own objects (cmake/speed.cmake uses ccache when found).
set -eu
: "${LOL_VERSION:?set LOL_VERSION to the release version, e.g. 0.1.0}"
sh ci/check-version.sh "$LOL_VERSION" # before building for ten minutes

apk add --no-cache build-base cmake ninja-build git curl zip unzip tar pkgconf linux-headers \
    perl python3 bash ccache jq file

export PATH="/usr/lib/ninja-build/bin:$PATH" # where Alpine's ninja-build puts `ninja`
export VCPKG_FORCE_SYSTEM_BINARIES=1 # vcpkg ships no musl or arm64 tool binaries
export VCPKG_ROOT=/opt/vcpkg
baseline=$(jq -r '."builtin-baseline"' vcpkg.json)
# No --filter: a blobless clone defers versions/baseline.json to configure, where a github.com
# timeout can red the release build. Shallow clone + a shallow, unfiltered fetch of the pinned
# baseline keeps its version blobs local (the same rule as bin/lib.sh's vcpkg_bootstrap).
# Git's partial-clone marker is extensions.partialClone: clear it as well as the remote keys,
# otherwise a warm blobless checkout still lazily fetches blobs during configure. A fresh checkout
# has none of these keys, so only unset keys that are actually present.
if [ -d "$VCPKG_ROOT/.git" ]; then
    for key in extensions.partialClone remote.origin.promisor remote.origin.partialclonefilter; do
        if git -C "$VCPKG_ROOT" config --get "$key" >/dev/null 2>&1; then
            git -C "$VCPKG_ROOT" config --unset "$key"
        fi
    done
fi
[ -d "$VCPKG_ROOT" ] || git clone --quiet --depth 1 https://github.com/microsoft/vcpkg "$VCPKG_ROOT"
if ! git -C "$VCPKG_ROOT" cat-file -e "$baseline:versions/baseline.json" 2>/dev/null; then
    attempt=0
    while [ "$attempt" -lt 3 ]; do
        attempt=$((attempt + 1))
        # A fetch can exit 0 without materializing the blob; verify it before stopping the retries.
        if git -C "$VCPKG_ROOT" fetch --quiet --depth 1 origin "$baseline" &&
            git -C "$VCPKG_ROOT" cat-file -e "$baseline:versions/baseline.json" 2>/dev/null; then break; fi
        [ "$attempt" -lt 3 ] || {
            echo "build-musl: could not fetch vcpkg baseline $baseline after 3 tries" >&2
            exit 1
        }
        sleep $((attempt * 5))
    done
fi
git -C "$VCPKG_ROOT" cat-file -e "$baseline:versions/baseline.json" 2>/dev/null || {
    echo "build-musl: vcpkg baseline $baseline has no local versions/baseline.json" >&2
    exit 1
}
git -C "$VCPKG_ROOT" checkout -q "$baseline"
"$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics

cmake --preset dist-linux -DVCPKG_OVERLAY_TRIPLETS="$PWD/ci/triplets" -DLOL_VERSION_STRING="$LOL_VERSION"
# lol only: the kernel bench in this preset is graded elsewhere (bench/run.sh, CI's kernel bench).
cmake --build --preset dist-linux --target lol

bin=build/dist-linux/lol
file "$bin" | grep -Eq 'statically linked|static-pie linked' || {
    file "$bin"
    echo "build-musl: $bin is not fully static" >&2
    exit 1
}
strip "$bin"
got=$("$bin" --version)
[ "$got" = "lol $LOL_VERSION" ] || {
    echo "build-musl: $bin --version printed '$got', want 'lol $LOL_VERSION'" >&2
    exit 1
}
ls -l "$bin"
# The size budget is graded on the binary that ships.
size=$(stat -c %s "$bin")
budget=$(jq -r '.binary_mb.budget' bench/budgets.json)
[ "$size" -le $((budget * 1024 * 1024)) ] || {
    echo "build-musl: $bin is $size bytes, over the $budget MiB budget (bench/budgets.json)" >&2
    exit 1
}
