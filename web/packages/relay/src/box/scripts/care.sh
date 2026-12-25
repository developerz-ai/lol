# What can go because it is made again by itself, and nothing else: never a file of a repo, a volume,
# an image with a name, or anything a running program uses.
#   measure           prints `<id> <bytes>`, and the build cache of docker as JSON after `@cache `
#   clean auto|asked <id>…   frees; prints the bytes gained. Exit 8: one ran by itself in this hour
export LC_ALL=C PATH=$PATH:$HOME/.local/bin:$HOME/.bun/bin:$HOME/.local/share/pnpm:/usr/local/bin
caches=${XDG_CACHE_HOME:-$HOME/.cache}

root() { if ((UID == 0)); then "$@"; else sudo -n "$@"; fi; }
may() { ((UID == 0)) || sudo -n true; } 2>/dev/null

# The bytes only this folder holds: a file that a project shares with it by a hard link would not
# be gained. The rest of the arguments are for find.
bytes() {
  [[ -d $1 ]] || return
  find "$@" -type f -links 1 -printf '%b\n' 2>/dev/null | awk '{ n += $1 } END { printf "%.0f\n", n * 512 }'
}
system_bytes() {
  root find "$@" -type f -printf '%b\n' 2>/dev/null | awk '{ n += $1 } END { printf "%.0f\n", n * 512 }'
}

# Whether a program of this tool runs, so that its cache must not go under its feet. By itself the
# clean-up stays away while the tool shows up in any command line: a dev server, a package runner, an
# editor's helper. After a person said yes only what installs or builds right now counts.
mode=asked
runs() { ps -eo args= | grep -Eq "(^|[/ ])($1)( |$)"; }
busy() { # tool
  local any now
  case $1 in
  npm) any='npm|npx|(npm|npx)-cli\.js' now='(npm|npm-cli\.js) (i|install|ci|add|update|up|exec|x)|npx|npx-cli\.js' ;;
  yarn) any='yarnpkg|yarn(-[0-9.]+)?(\.c?js)?' now=$any ;;
  pip) any='pip[0-9.]*|pipx' now='pip[0-9.]* (install|download|wheel)|pipx' ;;
  uv) any='uv|uvx' now=$any ;;
  bun) any='bun|bunx' now='bun (i|install|add|update|ci|x)|bunx' ;;
  pnpm) any='pnpm|pnpx|pnpm\.c?js' now='(pnpm|pnpm\.c?js) (i|install|add|update|up|dlx|exec)|pnpx' ;;
  cargo) any='cargo|rustc|rust-analyzer|cross' now=$any ;;
  # dpkg is given the downloaded packages one after the other, also by the nightly upgrades.
  apt) any='apt|apt-get|aptitude|dpkg|unattended-upgrade' now=$any ;;
  go) any='go|gopls|dlv' now='go (build|test|run|install|vet|generate|get|mod)|compile|gopls' ;;
  esac
  if [[ $mode == auto ]]; then runs "$any|$now"; else runs "$now"; fi
}

tell() { # id, one count of bytes per line
  awk -v id="$1" '{ n += $1 } END { if (n > 1048576) printf "%s %.0f\n", id, n }'
}

# Package caches whose folder can simply go: every package in it is downloaded again when needed.
# Not here: yarn's newer cache and bun's `links`, which projects use in place.
packages() { # what to do with each folder
  busy npm || "$1" "$HOME/.npm/_cacache"
  busy yarn || "$1" "$caches/yarn"
  busy pip || "$1" "$caches/pip"
  busy cargo || "$1" "$HOME/.cargo/registry/cache"
  busy bun || {
    local each
    for each in "$HOME"/.bun/install/cache/*; do
      [[ ${each##*/} == links ]] || "$1" "$each"
    done
  }
}

# The files `go clean -cache` removes: its fuzz corpus stays.
go_builds() {
  local each
  busy go && return
  for each in "$caches"/go-build/[0-9a-f][0-9a-f]; do "$1" "$each"; done
}

# Playwright's browsers that no project on this server asks for any more. Playwright notes in .links
# which installs of it there are, and each of those lists the versions it needs. Not told by when a
# browser was used last: many servers do not write that down (`noatime`).
old_browsers() {
  local root=$caches/ms-playwright dir link needed=' ' list
  for link in "$root"/.links/*; do
    [[ -f $link && -d $(<"$link") ]] || continue
    list=$(grep -oE '"[0-9]+(\.[0-9]+)*"' "$(<"$link")/browsers.json" 2>/dev/null | tr -d '"' | tr '\n' ' ')
    # An install that does not say what it needs: then nobody knows, and all of them stay.
    [[ $list ]] || return
    needed+="$list "
  done
  [[ $needed == *[0-9]* ]] || return
  for dir in "$root"/*-[0-9]*; do
    [[ -d $dir && $needed != *" ${dir##*-} "* ]] || continue
    [[ -n $(find /proc -maxdepth 2 -name exe -lname "$dir/*" -print -quit 2>/dev/null) ]] && continue
    echo "$dir"
  done
}

# Images without any name that a build has left behind when the next one took the name over. One that
# is pinned by its digest has a name, whatever `dangling` says; and one made by `docker commit`, or
# loaded from a file, can be somebody's work: only what a Dockerfile makes is made again.
nameless() {
  local id bytes
  command -v docker >/dev/null || return
  timeout 20 docker images -f dangling=true -f until=24h -q --no-trunc 2>/dev/null | sort -u |
    xargs -r docker image inspect \
      --format '{{if not (or .RepoTags .RepoDigests)}}{{.Id}} {{.Size}}{{end}}' 2>/dev/null |
    while read -r id bytes; do
      [[ $id && $(docker history --format '{{.Comment}}' "$id" 2>/dev/null | head -n 1) == buildkit.* ]] &&
        echo "$id $bytes"
    done
}

journals() { root sh -c 'ls /var/log/journal/*/*@*.journal' 2>/dev/null; }

measure() {
  # As docker itself finds it. Over the network it is another machine's cache.
  local sock=${DOCKER_HOST:-unix:///var/run/docker.sock}
  sock=${sock#unix://}
  { packages bytes
    [[ -d $HOME/.local/share/pnpm/store ]] && bytes "$HOME/.local/share/pnpm/store"
    may && system_bytes /var/cache/apt/archives -name '*.deb'; } | tell packages
  { go_builds bytes; bytes "$caches/ccache" -mtime +14; bytes "$HOME/.ccache" -mtime +14; } | tell builds
  old_browsers | while IFS= read -r dir; do bytes "$dir"; done | tell browsers
  if may; then
    # 200 MB of the journal stay.
    [[ -n $(journals) ]] && system_bytes /var/log/journal -name '*@*.journal' |
      awk '{ print ($1 > 209715200 ? $1 - 209715200 : 0) }' | tell journal
    system_bytes /var/crash /var/lib/systemd/coredump -mtime +7 | tell crashes
  fi
  nameless | awk '{ print $2 }' | tell docker-images
  if [[ -w $sock ]]; then
    printf '@cache '
    curl -s -m 60 --unix-socket "$sock" 'http://docker/system/df?type=build-cache'
    echo
  fi
  true
}

remove() { [[ -e $1 ]] && rm -rf -- "$1"; }

free() { # id
  case $1 in
  packages)
    packages remove
    command -v pnpm >/dev/null && ! busy pnpm && timeout 300 pnpm store prune
    command -v uv >/dev/null && ! busy uv && timeout 300 uv cache prune
    command -v apt-get >/dev/null && ! busy apt && may && root apt-get clean
    ;;
  builds)
    go_builds remove
    command -v ccache >/dev/null && { ccache --evict-older-than 14d || ccache -c; }
    ;;
  browsers) old_browsers | while IFS= read -r dir; do remove "$dir"; done ;;
  journal) may && root journalctl --vacuum-size=200M ;;
  crashes) may && root find /var/crash /var/lib/systemd/coredump -type f -mtime +7 -delete ;;
  docker-images) nameless | awk '{ print $1 }' | xargs -r docker rmi ;;
  docker-build)
    command -v docker >/dev/null && timeout 600 docker builder prune -af --filter until=168h
    ;;
  esac
} &>/dev/null </dev/null

room() { stat -f -c '%a %S' "$HOME" | awk '{ printf "%.0f\n", $1 * $2 }'; }

# Behind the work that goes on here. Not in the idle class: on a busy disk that never gets a turn.
{ renice -n 10 -p $$; ionice -c 2 -n 7 -p $$; } &>/dev/null
case $1 in
measure) measure ;;
clean)
  mkdir -p "$web" && exec 9>"$web/.clean" && flock -w 600 9 || exit 1
  if [[ $2 == auto ]]; then
    [[ -n $(find "$web/.cleaned" -mmin -60 2>/dev/null) ]] && exit 8
    touch "$web/.cleaned"
  fi
  before=$(room) mode=$2
  shift 2
  for id; do free "$id"; done
  after=$(room)
  echo $((after > before ? after - before : 0))
  ;;
esac
