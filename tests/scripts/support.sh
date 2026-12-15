# shellcheck shell=bash
# Shared by tests/scripts/*_test.sh: source it. Every test runs in a temp dir removed on exit, with
# HOME, git's global config and ccache pointed into it: never the real $HOME, never the network.

set -euo pipefail
src=${LOL_SOURCE_DIR:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}
scratch=$(mktemp -d "${TMPDIR:-/tmp}/lol-script-test.XXXXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
export HOME=$scratch/home GIT_CONFIG_GLOBAL=$scratch/home/.gitconfig GIT_CONFIG_NOSYSTEM=1
export CCACHE_DIR=$scratch/home/.cache/ccache
export GIT_AUTHOR_NAME=test GIT_AUTHOR_EMAIL=test@example.com
export GIT_COMMITTER_NAME=test GIT_COMMITTER_EMAIL=test@example.com
unset GITHUB_ACTIONS GITHUB_EVENT_NAME GITHUB_REF GITHUB_STEP_SUMMARY LOL_VERBOSE
mkdir -p "$HOME"
git config --global init.defaultBranch main
git config --global advice.detachedHead false
failures=0

# fail <message>: record a failure and go on, so one run names every broken case.
fail() { echo "FAIL: $*" >&2; failures=$((failures + 1)); }

# expect_eq <what> <want> <got>
expect_eq() { [[ $2 == "$3" ]] || fail "$1: want [$2], got [$3]"; }

# expect_has <what> <needle> <haystack>
expect_has() { grep -qF -- "$2" <<< "$3" || fail "$1: no [$2] in:"$'\n'"$3"; }

# expect_lacks <what> <needle> <haystack>
expect_lacks() { ! grep -qF -- "$2" <<< "$3" || fail "$1: unexpected [$2] in:"$'\n'"$3"; }

# fixture_repo <dir> <bin script>...: a git repo with an origin (a bare repo beside it) whose first
# commit holds the named bin/ scripts, bin/lib.sh and the manifests they read.
fixture_repo() {
    local dir=$1 script
    shift
    git init -q --bare "$dir.origin.git"
    git init -q "$dir"
    mkdir -p "$dir/bin"
    for script in lib.sh "$@"; do cp "$src/bin/$script" "$dir/bin/"; done
    cp "$src/vcpkg.json" "$src/CMakePresets.json" "$dir/"
    printf '/.claude/worktrees/\n/tmp/\n/build/\n' > "$dir/.gitignore"
    git -C "$dir" add -A
    git -C "$dir" commit -qm base
    git -C "$dir" remote add origin "$dir.origin.git"
    git -C "$dir" push -q -u origin main
}

# done_testing: the verdict.
done_testing() {
    if [[ $failures -ne 0 ]]; then
        echo "$failures failure(s)" >&2
        exit 1
    fi
    echo "ok"
}
