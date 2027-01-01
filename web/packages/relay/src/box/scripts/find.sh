# Looks for files, for the page: find <how many> <dirs> <paths>, names <dir> <most> <bytes>, or
# search <dir> <pattern> <for rg> <for grep> <-i or -s> <most lines> <bytes>. 3: not there.
# 4: not allowed. 16: that is no pattern, and why.
# The absolute path $1 without `.`, `..` and empty parts, in `flat`: by its letters, no link in it is
# followed. No process is started for it, nor for the next one.
flatten() {
  local part rest=$1/
  flat=
  while [[ $rest ]]; do
    part=${rest%%/*} rest=${rest#*/}
    case $part in '' | .) ;; ..) flat=${flat%/*} ;; *) flat+=/$part ;; esac
  done
  flat=${flat:-/}
}

# The repository that the folder $1 is in, in `root`; empty is `/`.
root_of() {
  root=$1
  until [[ -e $root/.git ]]; do
    [[ $root == /?* ]] || return 1
    root=${root%/*}
  done
}

# Every file under this folder, each with a NUL at its end, in no more than $1 seconds, or twice that.
all() {
  # What git ignores is listed as well when that is where somebody is.
  if [[ $(git rev-parse --is-inside-work-tree) == true ]] && ! git check-ignore -q .; then
    # What git has, also in the repositories it has in this one; then what it would take.
    timeout "$1" git --no-optional-locks ls-files --recurse-submodules -z || (($? != 124)) || return 124
    timeout "$1" git --no-optional-locks ls-files -o --exclude-standard -z
  else
    timeout "$1" find . -xdev -type d \( -name .git -o -name .hg -o -name .svn -o -name node_modules \
      -o -name __pycache__ -o -name .venv -o -name .cache -o -name .npm -o -name .bun -o -name .cargo \
      -o -name .rustup -o -name .gradle -o -name .m2 \) -prune -o -type f -printf '%P\0'
  fi
} 2>/dev/null

# Git also has names that are gone, that lead to a folder, or that are one: another repository. Those
# that are files are told, each after $1.
# shellcheck disable=SC2016 # that is for the bash it starts
there() { xargs -0r bash -c 'for each; do [[ ! -f $each ]] || printf "%s\0" "$0$each"; done' "$1" 2>/dev/null; }

case $1 in
  find)
    # Each folder, then those above it up to its repository: an agent names files from there.
    from=()
    for dir in "${@:3:$2}"; do
      from+=("$dir")
      root_of "$dir" || continue
      while [[ $dir != "$root" ]] && ((${#from[@]} < 40)); do dir=${dir%/*} && from+=("$dir"); done
    done
    for path in "${@:$2+3}"; do
      case $path in
        /*) dirs=('') ;;
        \~/*) dirs=("$HOME") path=${path:2} ;;
        *) dirs=("${from[@]}") ;;
      esac
      found=
      for dir in "${dirs[@]}"; do
        at=$dir/$path
        [[ $at != */.. ]] || at+=/
        above=${at%/*}/
        flatten "$above"
        # Above a link is above what it leads to, for all who open it. By its letters goes only what
        # leads through a folder that is not there.
        if [[ -d $above && ! $flat -ef $above ]]; then
          flat=$(cd -P -- "$above" 2>/dev/null && pwd) || continue
        fi
        flatten "$flat/${at##*/}"
        if [[ -f $flat ]]; then
          found=f dir=${flat%/*}
          root_of "$dir" || root=$dir
        elif [[ -d $flat ]]; then
          found=d root=$flat
        fi
        [[ -z $found ]] || break
      done
      if [[ $found ]]; then printf '%s%s\0%s\0' "$found" "$flat" "${root:-/}"; else printf '\0'; fi
    done
    ;;
  names)
    [[ -d $2 ]] || exit 3
    cd -- "$2" 2>/dev/null && [[ -r . ]] || exit 4
    # One that a merge left open is there three times, one after the other.
    all 20 | LC_ALL=C uniq -z | there '' | head -zn "$3" | head -c "$4"
    # Time was up: there may be more, and the last one may be half a name.
    ((PIPESTATUS[0] != 124)) || printf '\0/'
    ;;
  search)
    [[ -d $2 ]] || exit 3
    cd -- "$2" 2>/dev/null && [[ -r . ]] || exit 4
    look=(rg --no-config --crlf --max-columns 300 --max-columns-preview)
    # An rg from before 2020 has no such flag, and then grep does it, as where there is none.
    said=$("${look[@]}" -e "$3" -- /dev/null 2>&1)
    end=$?
    if ((end == 127)) || [[ $said == *max-columns-preview* ]]; then
      look=(grep -P) && export LC_ALL=C.UTF-8
      said=$("${look[@]}" -e "$3" -- /dev/null 2>&1)
      end=$?
    fi
    ((end < 2)) || { printf '%s\n' "$said" >&2 && exit 16; }
    # What is told of a line begins a little before the first find, and has an end. rg also puts a mark
    # on each side of all there are.
    if [[ ${look[0]} == rg ]]; then
      look+=(--no-messages --no-heading --color never -j1 -Hn0 "$6")
      look+=(-r $'${before}\1${near}\2${find}\3' -e "$4")
    else
      look+=(-sIoHnZ -e "$5")
      [[ $6 != -i ]] || look+=(-i)
    fi
    # One after the other, in the order of their names: so the first thousand are always the same.
    all 6 | LC_ALL=C sort -zu | there ./ | timeout 15 xargs -0r -s 1000000 "${look[@]}" -- 2>/dev/null |
      head -n "$7" | head -c "$8"
    late=("${PIPESTATUS[@]}")
    ((late[0] != 124 && late[3] != 124)) || printf '\0/'
    ;;
esac
