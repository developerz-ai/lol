# shellcheck shell=bash
# For what runs before Bun is known to be there (bin/setup) and the bench scripts: source it, never run
# it. The other scripts have the same in scripts/lib/toolchain.ts.

if [[ -z ${VCPKG_ROOT:-} ]]; then
    if [[ ${XDG_CACHE_HOME:-} == /* ]]; then
        VCPKG_ROOT="${XDG_CACHE_HOME%/}/lol-vcpkg"
    else
        VCPKG_ROOT="$HOME/.cache/lol-vcpkg"
    fi
fi
export VCPKG_ROOT
lol_script=bin/${0##*/}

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

# need_build_tools: called only by setup. CI provisions these before running setup.
need_build_tools() {
    local tool how
    local missing=() tools=(ccache mold)
    if [[ $OSTYPE == darwin* ]]; then tools=(ccache); fi
    for tool in "${tools[@]}"; do
        if ! command -v "$tool" >/dev/null; then missing+=("$tool"); fi
    done
    if [[ ${#missing[@]} -eq 0 ]]; then return 0; fi

    if ! grep -qs '^ID=ubuntu$' "${OS_RELEASE:-/etc/os-release}" || ! sudo -n true 2>/dev/null; then
        how="install ${missing[*]} with your package manager"
        if [[ $OSTYPE == darwin* ]]; then how="brew install ${missing[*]}"; fi
        echo "$lol_script: note: optional build tools missing: $how" >&2
        return 0
    fi

    local install=(apt-get install -y --no-install-recommends "${missing[@]}")
    echo "$lol_script: installing missing build tools: ${missing[*]}" >&2
    if ! sudo -n timeout -k 10s 300s apt-get update >&2; then
        echo "$lol_script: apt-get update failed; fix apt or install ${missing[*]} manually, then rerun bin/setup" >&2
        return 75
    fi
    if ! sudo -n timeout -k 10s 300s env DEBIAN_FRONTEND=noninteractive "${install[@]}" >&2; then
        echo "$lol_script: ${install[*]} failed; fix apt or install ${missing[*]} manually, then rerun bin/setup" >&2
        return 75
    fi
    for tool in "${missing[@]}"; do
        if ! command -v "$tool" >/dev/null; then
            echo "$lol_script: $tool still not on PATH after apt install; fix PATH, then rerun bin/setup" >&2
            return 75
        fi
    done
}

# tidy_ok: true when a clang-tidy of the major CI grades with runs here (TIDY_MAJOR in
# scripts/lib/llvm.ts; Homebrew's is not on PATH).
tidy_major=22
tidy_ok() {
    local tidy
    for tidy in "clang-tidy-$tidy_major" clang-tidy /opt/homebrew/opt/llvm{@22,}/bin/clang-tidy; do
        if [[ $("$tidy" --version 2>/dev/null) == *"version $tidy_major."* ]]; then return 0; fi
    done
    return 1
}

# need_tidy: without one, installs it on Ubuntu from LLVM's signed repository; a step that fails is
# named (75). On another system, or where sudo would ask a password that nobody is there to type, it
# is a note: only bin/check needs it.
need_tidy() {
    if tidy_ok; then return 0; fi
    local step steps=("ci/llvm-apt.sh $tidy_major" "sudo apt-get update"
        "sudo apt-get install -y clang-tidy-$tidy_major")
    if ! grep -qs '^ID=ubuntu$' "${OS_RELEASE:-/etc/os-release}" ||
        ! { [[ -t 0 ]] || sudo -n true; } 2>/dev/null; then
        local how="${steps[0]} && ${steps[1]} && ${steps[2]}"
        if [[ $OSTYPE == darwin* ]]; then how="brew install llvm@$tidy_major"; fi
        echo "$lol_script: note: no clang-tidy $tidy_major: bin/test works; bin/check refuses until: $how" >&2
        return 0
    fi
    echo "$lol_script: installing clang-tidy $tidy_major from apt.llvm.org, with sudo" >&2
    for step in "${steps[@]}" tidy_ok; do
        $step >&2 && continue
        echo "$lol_script: no clang-tidy $tidy_major: \`$step\` failed. All else is ready: bin/test works, bin/check refuses" >&2
        exit 75
    done
}
