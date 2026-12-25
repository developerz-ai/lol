# shellcheck shell=bash
# For what runs before Bun is known to be there (bin/setup) and bench/run.sh: source it, never run
# it. The other scripts have the same in scripts/lib/toolchain.ts.

export VCPKG_ROOT=${VCPKG_ROOT:-$HOME/.cache/lol-vcpkg}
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
