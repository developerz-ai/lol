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

# cxx_ok <compiler>: true when it compiles the C++23 library lol needs. A version check is not
# enough: Clang 19 on top of GCC 13's libstdc++ has no <print>, Apple's libc++ no stop_token.
cxx_ok() {
    command -v "$1" >/dev/null || return 1
    printf '%s\n' '#include <expected>' '#include <print>' '#include <stop_token>' \
        'int main() { std::println("{}", std::expected<bool, int>{std::stop_source{}.stop_possible()}.value()); }' |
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
    local candidates="g++-16 g++-15 g++-14 clang++-22 clang++-21 clang++-20 clang++-19 g++ clang++"
    # macOS: Homebrew's LLVM and no other (cmake/macos.cmake). It is not on PATH.
    if [[ $OSTYPE == darwin* ]]; then
        candidates="/opt/homebrew/opt/llvm@22/bin/clang++ /opt/homebrew/opt/llvm/bin/clang++"
    fi
    for cxx in $candidates; do
        if cxx_ok "$cxx"; then
            export CXX=$cxx
            case $cxx in
                g++*) cc=${cxx/g++/gcc} ;;
                *clang++*) cc=${cxx/clang++/clang} ;;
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
        local how="sudo apt-get install -y g++-14 (or clang-19)"
        if [[ $OSTYPE == darwin* ]]; then how="brew install llvm@22"; fi
        echo "$lol_script: no GCC 14+ or Clang 19+ ${CXX:+(CXX=$CXX is too old) }on PATH: $how, or set CXX" >&2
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

# lock9 [now]: flock(2) on descriptor 9, waiting for it or not. macOS has no flock(1), but a perl.
lock9() {
    if command -v flock >/dev/null; then
        flock ${1:+-n} 9
    else
        perl -e 'use Fcntl ":flock"; open(my $f, ">>&=", 9) or die "$!\n"; exit !flock($f, LOCK_EX | ($ARGV[0] ? LOCK_NB : 0))' "${1:-}"
    fi
}

# take_build <preset>: sets build_dir, build/<preset> or with LOL_SEAT=<name> build/<preset>@<name>
# (CMakePresets.json's binaryDir reads LOL_BUILD_SUFFIX), and locks it on descriptor 9 against
# bin/test and bin/check. (useSeat and lockBuild in scripts/lib/cmake.ts are the same rules.)
take_build() {
    if [[ -n ${LOL_SEAT:-} && ! $LOL_SEAT =~ ^[a-z0-9][a-z0-9-]{0,31}$ ]]; then
        echo "$lol_script: bad LOL_SEAT=$LOL_SEAT (want 1-32 of a-z 0-9 -, starting with a letter or digit)" >&2
        exit 64
    fi
    export LOL_BUILD_SUFFIX=${LOL_SEAT:+@$LOL_SEAT}
    build_dir=build/$1$LOL_BUILD_SUFFIX
    local said=
    while :; do
        mkdir -p "$build_dir"
        if ! { exec 9>>"$build_dir/.lol-lock"; } 2>/dev/null; then
            # Renamed away since the mkdir (bin/doctor)? Then again. Another error says so and ends.
            if [[ -d $build_dir ]]; then : >>"$build_dir/.lol-lock" || exit 1; fi
            continue
        fi
        if ! lock9 now; then
            # Never wait inside a heavy slot: the holder may be waiting for one, and neither would move.
            if [[ -n ${ULTIMATE_HEAVY_HOLD:-} ]]; then
                echo "$lol_script: $build_dir is in use by another run, which may still wait for a heavy slot, and this run already holds one: run it without \`heavy\`, or with LOL_SEAT=<name> for a build dir of its own" >&2
                exit 75
            fi
            if [[ -z $said ]]; then echo "$lol_script: waiting for another run to leave $build_dir (LOL_SEAT=<name> builds apart)" >&2; fi
            said=1
            lock9
        fi
        # bin/doctor may have pruned the directory since it was opened: then this is nobody's lock.
        if [[ /dev/fd/9 -ef $build_dir/.lol-lock ]]; then break; fi
    done
}

# configure <preset>: configure $build_dir (take_build) when it has no build files, and from scratch
# (--fresh) when it was configured with another compiler than $CXX (CMake would otherwise keep the
# old one silently) or another dependency set than now. (scripts/lib/cmake.ts is the same rule for the TypeScript scripts.)
configure() {
    local preset=$1 cache=$build_dir/CMakeCache.txt record=$build_dir/lol-deps.sha256 have want deps fresh=()
    deps=$(deps_hash)
    if [[ -f $cache ]]; then
        have=$(sed -n 's/^CMAKE_CXX_COMPILER:[A-Z]*=//p' "$cache")
        want=$(command -v "${CXX:-c++}" || true)
        if [[ -n $have && -n $want && $(realpath -- "$have") != $(realpath -- "$want") ]]; then fresh=(--fresh); fi
    fi
    # Another dependency set: CMake's cached package paths point into the old vcpkg tree.
    if [[ (-f $build_dir/build.ninja || -f $cache) && $(cat "$record" 2>/dev/null) != "$deps" ]]; then fresh=(--fresh); fi
    if [[ ! -f $build_dir/build.ninja || ${#fresh[@]} -gt 0 ]]; then
        step "$preset configure" cmake --preset "$preset" --log-level=WARNING ${fresh[@]+"${fresh[@]}"}
        echo "$deps" >"$record"
    fi
}

# deps_hash: the hash of what decides the vcpkg tree (vcpkg.json, vcpkg-configuration.json, the
# overlay ports), each file as `path NUL content NUL` in byte order: scripts/lib/cmake.ts's
# dependencySet, so both scripts read what the other wrote.
deps_hash() {
    local f files=(vcpkg.json vcpkg-configuration.json)
    if [[ -d vcpkg-ports ]]; then
        while IFS= read -r f; do files+=("$f"); done < <(find vcpkg-ports -type f | LC_ALL=C sort)
    fi
    for f in "${files[@]}"; do
        if [[ -f $f ]]; then printf '%s\0' "$f"; cat -- "$f"; printf '\0'; fi
    done | sha256sum | cut -d' ' -f1
}

# build <preset>: build, past a failing translation unit (ninja -k 0).
build() {
    cmake --build --preset "$1" -- -k 0
}
