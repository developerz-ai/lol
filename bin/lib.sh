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

# ---- steps: terse output, full logs, timings -------------------------------------------------
# step <name> <command>...: run one stage of a script. Its output goes to tmp/lol/<script>/<n>-<name>.log;
# the terminal gets one line per step (on a TTY, or with LOL_VERBOSE=1 the full output) and, on
# failure, the error lines of the log. In GitHub Actions the output streams in a folded group, so
# `gh run view --log-failed` keeps it. A failure exits 1; a step that exits 75 (a precondition is
# missing) passes 75 through. `finish` prints the one-line summary.
lol_logs=${LOL_LOGS:-$PWD/tmp/lol/${lol_script#bin/}}
lol_steps=()
lol_start=$SECONDS
lol_step_n=0

# excerpt <log>: what broke, deduped: first every file that failed to build (ninja's FAILED: lines,
# all of them: builds keep going, see build()), then the diagnostics (compiler, linker, tidy,
# ctest, Catch2, sanitizers), at most 60. Without either, the log's last 15 lines.
excerpt() {
    # One streaming pass: memory is bounded by the caps, not by the log's size.
    # Diagnostics: compiler, linker and tidy; Catch2 FAILED:; ctest's failed entries and its closing
    # list; sanitizer reports; the scripts' own "<script>: ..." refusals.
    sed -E 's/\x1b\[[0-9;]*m//g' "$1" | awk -v max_files=200 -v max_hits=60 '
        /^FAILED: / {
            f = $0; sub(/^FAILED: /, "", f); sub(/ +$/, "", f)
            if (nf < max_files && !(f in seen_f)) { seen_f[f] = 1; files[++nf] = f }
            next
        }
        /: (fatal )?error:|: warning:|FAILED:|\*\*\*(Failed|Timeout|Exception)|undefined reference|Sanitizer|runtime error:/ ||
        /^[[:space:]]+[0-9]+ - .* \((Failed|Timeout|SEGFAULT|Subprocess aborted)\)$/ ||
        /^[a-z\/_.-]+: .*(is red|refused|missing|no [a-z_\/.]+ at )/ {
            h = $0; sub(/^[[:space:]]+/, "", h)
            if (nh < max_hits && !(h in seen_h)) { seen_h[h] = 1; hits[++nh] = h }
        }
        { tail[NR % 15] = $0 }
        END {
            if (nf > 0) {
                printf "failed to build (%d):\n", nf
                for (i = 1; i <= nf; i++) print "  " files[i]
            }
            if (nh > 0) {
                if (nf > 0) print "diagnostics:"
                for (i = 1; i <= nh; i++) print hits[i]
            } else if (nf == 0) {
                for (i = NR - 14; i <= NR; i++) if (i > 0) print tail[i % 15]
            }
        }'
}

# build <preset> [target...]: build, and keep going past a failing translation unit (ninja -k 0),
# so one round reports every broken file instead of the first.
build() {
    local preset=$1 targets=()
    shift
    [[ $# -eq 0 ]] || targets=(--target "$@")
    cmake --build --preset "$preset" "${targets[@]}" -- -k 0
}

step() {
    local name=$1 status=0 start=$SECONDS log secs
    shift
    lol_step_n=$((lol_step_n + 1))
    mkdir -p "$lol_logs"
    [[ $lol_step_n -eq 1 ]] && rm -f "$lol_logs"/*.log
    log=$lol_logs/$(printf '%02d' "$lol_step_n")-${name// /-}.log
    if [[ -n ${GITHUB_ACTIONS:-} || -n ${LOL_VERBOSE:-} ]]; then
        [[ -n ${GITHUB_ACTIONS:-} ]] && echo "::group::$lol_script: $name"
        "$@" 2>&1 | tee "$log" || status=${PIPESTATUS[0]}
        [[ -n ${GITHUB_ACTIONS:-} ]] && echo "::endgroup::"
    else
        "$@" > "$log" 2>&1 || status=$?
    fi
    secs=$((SECONDS - start))
    lol_steps+=("$name ${secs}s")
    if [[ -n ${GITHUB_STEP_SUMMARY:-} ]]; then
        printf '| %s | %s | %ss |\n' "$name" "$([[ $status -eq 0 ]] && echo ok || echo "exit $status")" "$secs" >> "$GITHUB_STEP_SUMMARY"
    fi
    if [[ $status -ne 0 ]]; then
        # Also in CI: after the streamed log, the digest is the part a reader (or pr-wait) needs.
        excerpt "$log" | sed 's/^/  /' >&2
        if [[ $status -eq 75 ]]; then
            echo "$lol_script: $name refused to grade (a precondition is missing) after ${secs}s · log ${log#"$PWD"/}" >&2
            exit 75
        fi
        echo "$lol_script: $name is red after ${secs}s · log ${log#"$PWD"/}" >&2
        exit 1
    fi
    if [[ -t 2 && -z ${GITHUB_ACTIONS:-} && -z ${LOL_VERBOSE:-} ]]; then echo "  $name ${secs}s" >&2; fi
}

# step_log <name>: the log file of the step named <name> in this run.
step_log() {
    local found=("$lol_logs"/*-"${1// /-}".log)
    printf '%s\n' "${found[-1]}"
}

# finish <verdict> [extra]: the one-line summary: verdict, total time, each step's time, ccache, logs.
finish() {
    local cc steps
    cc=$(ccache_report)
    steps=$(printf '%s, ' "${lol_steps[@]}")
    echo "$lol_script: $1 in $((SECONDS - lol_start))s (${steps%, })${2:+ · $2}${cc:+ · $cc} · logs ${lol_logs#"$PWD"/}/" >&2
}

# configure <preset> [--always]: configure build/<preset> when it has no build files (or always),
# and from scratch (--fresh) when it was configured with another compiler than $CXX: CMake would
# otherwise keep the old compiler silently, and bin/ci gcc-14 would grade with whatever came first.
configure() {
    local preset=$1 cache=build/$1/CMakeCache.txt have want fresh=()
    if [[ -f $cache ]]; then
        have=$(sed -n 's/^CMAKE_CXX_COMPILER:[A-Z]*=//p' "$cache")
        want=$(command -v "${CXX:-c++}" || true)
        if [[ -n $have && -n $want && $(realpath -- "$have") != $(realpath -- "$want") ]]; then fresh=(--fresh); fi
    fi
    if [[ ${2:-} == --always || ! -f build/$preset/build.ninja || ${#fresh[@]} -gt 0 ]]; then
        step "$preset configure" cmake --preset "$preset" --log-level=WARNING "${fresh[@]}"
    fi
}

# ---- change detection, shared by bin/check, bin/test --changed and the CI tidy scope ----------

# change_base: the commit a branch is compared with: the PR's base in a GitHub pull_request run (the
# checkout is the merge commit, its first parent is the base), else the merge base with origin/main.
# Empty when there is none (a shallow clone): callers then check everything.
change_base() {
    if [[ ${GITHUB_EVENT_NAME:-} == pull_request ]]; then
        git rev-parse --verify --quiet HEAD^1 || true
    else
        git merge-base HEAD origin/main 2>/dev/null || true
    fi
}

# changed_files <base>: files changed against <base>, committed or not, plus untracked ones; deletions
# left out.
changed_files() {
    {
        git diff --name-only --diff-filter=d "$1"
        git ls-files --others --exclude-standard
    } | sort -u
}

# module_of <path>: the module (= Catch2 tag = ctest label) a path belongs to, or nothing.
#   src/lol/<m>/... · src/lol/<m>.cpp|hpp · tests/<m>[_x]_test.cpp · tests/support/<m>_fakes.hpp → <m>
#   bin/... · tests/scripts/... → scripts
module_of() {
    sed -nE 's#^src/lol/([a-z0-9_]+)(/.*|\.[ch]pp)$#\1#p
        s#^tests/([a-z0-9]+)(_[a-z0-9_]*)?_test\.cpp$#\1#p
        s#^tests/support/([a-z0-9]+)_fakes\.hpp$#\1#p
        s#^(bin|tests/scripts)/.*#scripts#p' <<< "$1"
}

# includers <path>...: every src/ and tests/ .cpp that includes one of <path> (repo-relative),
# directly or through other headers of ours. lol's own includes are quoted and rooted at src/ or
# tests/ ("lol/x/y.hpp", "support/z.hpp"), or relative to the including file; that is the whole
# graph, so this needs no build. A .cpp in <path> is listed too.
includers() {
    git ls-files -- 'src/*.[ch]pp' 'tests/*.[ch]pp' | xargs -r grep -HoE '^[[:space:]]*#[[:space:]]*include[[:space:]]*"[^"]+"' |
        sed -E 's/:[^"]*"/\t/; s/"$//' |
        awk -F'\t' -v targets="$(printf '%s\n' "$@")" '
            function dir(p) { sub(/\/[^\/]*$/, "", p); return p }
            # norm: fold "." and ".." segments, as the compiler resolves them.
            function norm(p,    n, i, k, seg, out) {
                n = split(p, seg, "/"); k = 0
                for (i = 1; i <= n; i++) {
                    if (seg[i] == "." || seg[i] == "") continue
                    if (seg[i] == ".." && k > 0 && out[k] != "..") { k--; continue }
                    out[++k] = seg[i]
                }
                p = ""; for (i = 1; i <= k; i++) p = p (i > 1 ? "/" : "") out[i]
                return p
            }
            BEGIN { n = split(targets, t, "\n"); for (i = 1; i <= n; i++) if (t[i] != "") want[t[i]] = 1 }
            { file[NR] = $1; inc[NR] = $2; present[$1] = 1 }
            END {
                # Resolve each include to a tracked file: next to the includer, then src/, then tests/.
                for (i = 1; i <= NR; i++) {
                    r = ""
                    split(dir(file[i]) "/" inc[i] "\tsrc/" inc[i] "\ttests/" inc[i], c, "\t")
                    for (k = 1; k <= 3; k++) { c[k] = norm(c[k]); if (c[k] in present || c[k] in want) { r = c[k]; break } }
                    if (r != "") edge[r] = edge[r] "\t" file[i]
                }
                for (w in want) { queue[++q] = w; seen[w] = 1 }
                for (h = 1; h <= q; h++) {
                    m = split(edge[queue[h]], e, "\t")
                    for (k = 1; k <= m; k++) if (e[k] != "" && !(e[k] in seen)) { seen[e[k]] = 1; queue[++q] = e[k] }
                }
                for (f in seen) if (f ~ /\.cpp$/) print f
            }' | sort
}

# ---- ccache ----------------------------------------------------------------------------------
# ccache_mark / ccache_report: ccache hits and misses since the mark, as "ccache H/T hit (P%)" on
# stdout (nothing without a mark). The cache is shared by every build on the box, so on a busy box
# the numbers include its neighbours.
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
    [[ -n ${ccache_hit0:-} ]] || return 0
    local hit miss
    read -r hit miss < <(ccache_counts)
    hit=$((hit - ccache_hit0))
    miss=$((miss - ccache_miss0))
    if [[ $((hit + miss)) -gt 0 ]]; then
        echo "ccache $hit/$((hit + miss)) hit ($((100 * hit / (hit + miss)))%)"
    else
        echo "ccache: nothing compiled"
    fi
}
