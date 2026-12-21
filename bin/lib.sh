# shellcheck shell=bash
# Shared by the bin/ scripts: source it, never run it.
# Exit-code contract: 75 = a precondition is missing (refused to grade), 1 = red.

export VCPKG_ROOT=${VCPKG_ROOT:-$HOME/.cache/lol-vcpkg}
lol_script=bin/${0##*/}

# need <tool>...: exit 75 naming every missing tool.
need() {
    local missing=() tool
    for tool in "$@"; do command -v "$tool" >/dev/null || missing+=("$tool"); done
    if [[ ${#missing[@]} -gt 0 ]]; then
        echo "$lol_script: missing ${missing[*]}: run bin/setup" >&2
        exit 75
    fi
}

need_vcpkg() {
    if [[ ! -x $VCPKG_ROOT/vcpkg ]]; then
        echo "$lol_script: no vcpkg at $VCPKG_ROOT: run bin/setup" >&2
        exit 75
    fi
}

# vcpkg_bootstrap <root> <baseline> [url]: provision a vcpkg checkout whose pinned baseline's
# version files are local, never promisor-only. A --filter=blob:none clone leaves
# versions/baseline.json (and every port version) on the promisor remote, so vcpkg re-fetches them
# from github.com at configure and a timeout reddens an otherwise clean tidy leg (issue #127).
# A shallow, unfiltered clone of the tip plus a shallow, unfiltered fetch of the pinned baseline
# commit materializes every blob configure reads, so configure needs no network.
vcpkg_bootstrap() {
    local root=$1 baseline=$2 url=${3:-https://github.com/microsoft/vcpkg} attempt

    # A checkout left by an older setup is a partial clone: drop every promisor marker so a missing
    # blob is reported locally instead of silently re-fetched from the network, and so our fetch
    # below is complete. Git marks a partial clone with extensions.partialClone; clearing only
    # remote.origin.promisor leaves lazy fetching on. Unset only keys that are present: a failed
    # unset on a real checkout must be red, not swallowed.
    if [[ -d $root/.git ]]; then
        local key
        for key in extensions.partialClone remote.origin.promisor remote.origin.partialclonefilter; do
            if git -C "$root" config --get "$key" >/dev/null 2>&1; then
                git -C "$root" config --unset "$key"
            fi
        done
    fi

    if [[ ! -d $root/.git ]]; then
        echo "bin/setup: cloning vcpkg into $root" >&2
        # No --filter: blobs must be local. --depth 1 keeps the clone small; the pinned baseline
        # commit is fetched below with its whole tree (versions/baseline.json, port versions).
        git clone --quiet --depth 1 "$url" "$root"
    fi

    # Check the blob, not just the commit: a partial clone passes <commit>^{commit} while
    # `git show <commit>:versions/baseline.json` still reaches out to the promisor remote.
    if ! git -C "$root" cat-file -e "$baseline:versions/baseline.json" 2>/dev/null; then
        echo "bin/setup: fetching vcpkg baseline ${baseline:0:9} into $root" >&2
        # Three tries: one flaky github.com moment during setup need not cost a whole CI leg.
        for attempt in 1 2 3; do
            # A fetch can exit 0 without materializing the blob (an empty/missing ref). Verify
            # after each try; otherwise configure is again the first to find the blob absent.
            if git -C "$root" fetch --quiet --depth 1 origin "$baseline" &&
                git -C "$root" cat-file -e "$baseline:versions/baseline.json" 2>/dev/null; then
                break
            fi
            if [[ $attempt -eq 3 ]]; then
                echo "bin/setup: could not fetch vcpkg baseline $baseline after 3 tries" >&2
                return 1
            fi
            sleep $((attempt * 5))
        done
    fi

    # Configure must never be the first to discover a missing blob: that is the 302 s timeout.
    if ! git -C "$root" cat-file -e "$baseline:versions/baseline.json" 2>/dev/null; then
        echo "bin/setup: vcpkg baseline $baseline has no local versions/baseline.json: cannot grade" >&2
        return 1
    fi
}

# cxx_ok <compiler>: true when it compiles the C++23 library lol needs. A version check is not
# enough: Clang 19 on top of GCC 13's libstdc++ has no <print>.
cxx_ok() {
    command -v "$1" >/dev/null || return 1
    printf '%s\n' '#include <expected>' '#include <generator>' '#include <print>' \
        'int main() { std::println("{}", std::expected<int, int>{1}.value()); }' |
        "$1" -std=c++23 -x c++ -fsyntax-only - 2>/dev/null
}

# pick_cxx: keep a capable $CXX, else export the first capable compiler on PATH as CXX (and its
# C twin as CC). A distro default `c++` is often GCC 13, which lacks <print>. Returns 1 if none.
pick_cxx() {
    local cxx cc
    if [[ -n ${CXX:-} ]]; then
        cxx_ok "$CXX"
        return
    fi
    for cxx in g++-16 g++-15 g++-14 clang++-22 clang++-21 clang++-20 clang++-19 g++ clang++; do
        if cxx_ok "$cxx"; then
            export CXX=$cxx
            case $cxx in
                g++*) cc=${cxx/g++/gcc} ;;
                clang++*) cc=${cxx/clang++/clang} ;;
            esac
            if [[ -z ${CC:-} ]] && command -v "$cc" >/dev/null; then export CC=$cc; fi
            return 0
        fi
    done
    return 1
}

# need_cxx: pick_cxx or exit 75 with the install line.
need_cxx() {
    if ! pick_cxx; then
        echo "$lol_script: no GCC 14+ or Clang 19+ ${CXX:+(CXX=$CXX is too old) }on PATH:" \
            "sudo apt-get install -y g++-14 (or clang-19), or set CXX" >&2
        exit 75
    fi
}

# step <name> <command>...: run it; on failure name the step and exit 1, or pass 75 through
# (the step could not grade: a precondition is missing). The TypeScript scripts (scripts/lib/log.ts)
# log and digest their steps; these shell ones (dev, mem) stay plain.
step() {
    local name=$1 status=0
    shift
    "$@" || status=$?
    if [[ $status -eq 75 ]]; then
        echo "$lol_script: $name refused to grade (a precondition is missing)" >&2
        exit 75
    elif [[ $status -ne 0 ]]; then
        echo "$lol_script: $name is red" >&2
        exit 1
    fi
}

# configure <preset>: configure build/<preset> when it has no build files, and from scratch
# (--fresh) when it was configured with another compiler than $CXX (CMake would otherwise keep the
# old one silently) or another dependency set than now. (scripts/lib/cmake.ts is the same rule for the TypeScript scripts.)
configure() {
    local preset=$1 cache=build/$1/CMakeCache.txt record=build/$1/lol-deps.sha256 have want deps fresh=()
    deps=$(deps_hash)
    if [[ -f $cache ]]; then
        have=$(sed -n 's/^CMAKE_CXX_COMPILER:[A-Z]*=//p' "$cache")
        want=$(command -v "${CXX:-c++}" || true)
        if [[ -n $have && -n $want && $(realpath -- "$have") != $(realpath -- "$want") ]]; then fresh=(--fresh); fi
    fi
    # Another dependency set: CMake's cached package paths point into the old vcpkg tree.
    if [[ (-f build/$preset/build.ninja || -f $cache) && $(cat "$record" 2>/dev/null) != "$deps" ]]; then fresh=(--fresh); fi
    if [[ ! -f build/$preset/build.ninja || ${#fresh[@]} -gt 0 ]]; then
        step "$preset configure" cmake --preset "$preset" --log-level=WARNING "${fresh[@]}"
        echo "$deps" >"$record"
    fi
}

# deps_hash: the hash of what decides the vcpkg tree (vcpkg.json, vcpkg-configuration.json, the
# overlay ports), each file as `path NUL content NUL` in byte order: scripts/lib/cmake.ts's
# dependencySet, so both scripts read what the other wrote.
deps_hash() {
    local f files=(vcpkg.json vcpkg-configuration.json)
    if [[ -d vcpkg-ports ]]; then mapfile -t -O 2 files < <(find vcpkg-ports -type f | LC_ALL=C sort); fi
    for f in "${files[@]}"; do
        if [[ -f $f ]]; then printf '%s\0' "$f"; cat -- "$f"; printf '\0'; fi
    done | sha256sum | cut -d' ' -f1
}

# build <preset>: build, past a failing translation unit (ninja -k 0).
build() {
    cmake --build --preset "$1" -- -k 0
}
