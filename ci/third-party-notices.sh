#!/bin/sh
# The licence texts of what is linked into the release binary, on stdout: release.yml ships them as
# THIRD-PARTY-NOTICES in each archive and beside it.
#   sh ci/third-party-notices.sh <build dir> [<name>=<file>...]
# The packages are the ones vcpkg installed for that build and gave a header or a library to it, each
# with the text that its port installed. <name>=<file>: what comes from elsewhere (the C and the C++
# library). Nothing is listed by hand: one without a text ends the build.
set -eu
build=${1:?usage: third-party-notices.sh <build dir> [<name>=<file>...]}
shift
fail() {
    echo "third-party-notices: $*" >&2
    exit 1
}
# Where vcpkg installed them, which cmake/vcpkg_installed.cmake decides: the build knows.
tree=$(sed -n 's|^md4c_DIR:[A-Z]*=\(.*\)/share/md4c$|\1|p' "$build/CMakeCache.txt" 2>/dev/null)
[ -n "$tree" ] || fail "no $build/CMakeCache.txt with vcpkg's packages: configure it first"
triplet=${tree##*/}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
# A line for each: its text's checksum, its name, the file. Packages with one text show it once.
for list in "${tree%/*}"/vcpkg/info/*_"$triplet".list; do
    [ -e "$list" ] || fail "no packages in ${tree%/*}/vcpkg/info"
    grep -qE "^$triplet/(include|lib)/." "$list" || continue # a tool of the build, a script
    name=$(basename "$list" "_$triplet.list")
    text=$tree/share/${name%%_*}/copyright
    [ -s "$text" ] || fail "${name%%_*} has no licence text: its port has to install one (vcpkg_install_copyright)"
    echo "$(cksum <"$text" | tr ' ' -) $(echo "$name" | tr _ ' ')	$text"
done >"$work/all"
for given; do
    [ -s "${given#*=}" ] || fail "${given%%=*} has no licence text: no ${given#*=}"
    echo "$(cksum <"${given#*=}" | tr ' ' -) ${given%%=*}	${given#*=}"
done >>"$work/all"

echo "lol is made with the software below. Each part is under its own licence."
rule='================================================================================'
LC_ALL=C sort -k 2 "$work/all" | awk -F '\t' -v rule="$rule" '
    { sum = $1; sub(/ .*/, "", sum); name = $1; sub(/^[^ ]* /, "", name) }
    !(sum in names) { order[++n] = sum; file[sum] = $2 }
    { names[sum] = names[sum] (names[sum] == "" ? "" : ", ") name }
    END {
        for (i = 1; i <= n; i++) {
            print "\n" rule
            print names[order[i]] "\n"
            while ((getline line < file[order[i]]) > 0) { sub(/\r$/, "", line); print line }
        }
    }'
