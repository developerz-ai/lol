#!/bin/sh
# Builds the release binary: fully static (musl) inside Alpine, used by .github/workflows/release.yml.
#   docker run --rm -v "$PWD:/src" -w /src -e LOL_VERSION=0.1.0 alpine:3.23 sh ci/build-musl.sh
# Output: build/dist-linux/lol, stripped, `lol --version` checked. vcpkg (pinned to the
# manifest's baseline) downloads and builds every dependency; set VCPKG_BINARY_SOURCES to cache.
set -eu
: "${LOL_VERSION:?set LOL_VERSION to the release version, e.g. 0.1.0}"
# The tag filter in release.yml is a glob: refuse here, before building, what is not SemVer.
printf '%s\n' "$LOL_VERSION" | grep -Eq '^(0|[1-9][0-9]*)(\.(0|[1-9][0-9]*)){2}(-[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?$' || {
    echo "build-musl: '$LOL_VERSION' is not a version like 0.1.0 or 0.2.0-rc.1" >&2
    exit 1
}

apk add --no-cache build-base cmake ninja-build git curl zip unzip tar pkgconf linux-headers \
    perl python3 bash ccache jq file

export PATH="/usr/lib/ninja-build/bin:$PATH" # where Alpine's ninja-build puts `ninja`
export VCPKG_FORCE_SYSTEM_BINARIES=1 # vcpkg ships no musl or arm64 tool binaries
export VCPKG_ROOT=/opt/vcpkg
baseline=$(jq -r '."builtin-baseline"' vcpkg.json)
[ -d "$VCPKG_ROOT" ] || git clone --filter=blob:none https://github.com/microsoft/vcpkg "$VCPKG_ROOT"
git -C "$VCPKG_ROOT" checkout -q "$baseline"
"$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics

cmake --preset dist-linux -DLOL_VERSION_STRING="$LOL_VERSION"
cmake --build --preset dist-linux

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
