# Shared by the bin/ scripts: source it, never run it.
# Exit-code contract: 75 = a precondition is missing (refused to grade), 1 = red.

export VCPKG_ROOT=${VCPKG_ROOT:-$HOME/.cache/lol-vcpkg}
lol_script=${0##*/}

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

# cxx_ok <compiler>: true when it is GCC 14+ or Clang 19+ (C++23 <print>, <expected>, <generator>).
cxx_ok() {
    local cxx=$1 want=14 have
    command -v "$cxx" >/dev/null || return 1
    "$cxx" --version 2>/dev/null | grep -q clang && want=19
    have=$("$cxx" -dumpfullversion 2>/dev/null || "$cxx" -dumpversion 2>/dev/null) || return 1
    [[ ${have%%.*} =~ ^[0-9]+$ ]] && ((${have%%.*} >= want))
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

# step <name> <command>...: run it; on failure name the step and exit 1.
step() {
    local name=$1
    shift
    if ! "$@"; then
        echo "$lol_script: $name is red" >&2
        exit 1
    fi
}

# ccache_mark / ccache_report: one line of ccache hits and misses for this run. The cache is
# shared by every build on the box, so on a busy box the numbers include its neighbours.
ccache_counts() {
    ccache --print-stats 2>/dev/null | awk '
        $1 == "direct_cache_hit" || $1 == "preprocessed_cache_hit" { hit += $2 }
        $1 == "cache_miss" { miss += $2 }
        END { print hit + 0, miss + 0 }'
}

ccache_mark() {
    command -v ccache >/dev/null || return 0
    read -r ccache_hit0 ccache_miss0 < <(ccache_counts)
}

ccache_report() {
    command -v ccache >/dev/null || return 0
    local hit miss
    read -r hit miss < <(ccache_counts)
    hit=$((hit - ${ccache_hit0:-0}))
    miss=$((miss - ${ccache_miss0:-0}))
    if [[ $((hit + miss)) -gt 0 ]]; then
        echo "$lol_script: ccache $hit hits, $miss misses ($((100 * hit / (hit + miss)))% hit)" >&2
    else
        echo "$lol_script: ccache: nothing compiled" >&2
    fi
}
