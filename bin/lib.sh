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
