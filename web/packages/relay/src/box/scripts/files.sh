# The files of a folder, for the page: list <dir>, changed <dir>, find <how many> <dirs> <paths>,
# names <dir> <most> <bytes>, read <path> <most>, or write <path> <stamp> <bytes> with the new text on
# stdin. Every answer begins with a line, or a NUL ends each part of it. 3: not there. 4: not allowed.
# 6: too large. 11: it is not what was read before.
stamp() { local sum; sum=$(sha256sum <"$1") && printf %s "${sum%% *}"; }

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

case $1 in
  list)
    [[ -d $2 ]] || exit 3
    cd -- "$2" 2>/dev/null && [[ -r . ]] || exit 4
    printf '%s\0' "$PWD"
    # A link counts as what it leads to; one that leads nowhere is left out, as a socket is. First
    # what makes it a repository: the page asks git about each, also where the list is cut.
    here() { find -L . -mindepth 1 -maxdepth 1 "$@" \( -type d -o -type f \) -printf '%y %s %f\0' 2>/dev/null; }
    { here -name .git; here ! -name .git; } | head -zn 2001
    ;;
  changed)
    # An agent may be at work there: git writes nothing for this, not even its index.
    root=$(git -C "$2" rev-parse --show-toplevel 2>/dev/null) || exit 0
    printf '%s\0' "$root"
    timeout 10 git --no-optional-locks -C "$root" status --porcelain=v1 -z -uall 2>/dev/null | head -zn 1001
    # 141: it had more to say than anybody listens to.
    case ${PIPESTATUS[0]} in 0 | 141) ;; *) echo 'git could not say what has changed there.' >&2 && exit 1 ;; esac
    ;;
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
    all() {
      # What git ignores is listed as well when that is where somebody is.
      if [[ $(git rev-parse --is-inside-work-tree) == true ]] && ! git check-ignore -q .; then
        # What git has, also in the repositories it has in this one; then what it would take.
        timeout 20 git --no-optional-locks ls-files --recurse-submodules -z || (($? != 124)) || return 124
        timeout 20 git --no-optional-locks ls-files -o --exclude-standard -z
      else
        timeout 10 find . -xdev -type d \( -name .git -o -name .hg -o -name .svn -o -name node_modules \
          -o -name __pycache__ -o -name .venv -o -name .cache -o -name .npm -o -name .bun -o -name .cargo \
          -o -name .rustup -o -name .gradle -o -name .m2 \) -prune -o -type f -printf '%P\0'
      fi
    }
    # Git also has names that are gone, that lead to a folder, or that are one: another repository.
    # shellcheck disable=SC2016 # that is for the bash it starts
    there() { xargs -0r bash -c 'for each; do [[ ! -f $each ]] || printf "%s\0" "$each"; done' _; }
    # One that a merge left open is there three times, one after the other.
    all 2>/dev/null | LC_ALL=C uniq -z | there 2>/dev/null | head -zn "$3" | head -c "$4"
    # Time was up: there may be more, and the last one may be half a name.
    ((PIPESTATUS[0] != 124)) || printf '\0/'
    ;;
  read)
    [[ -f $2 ]] || exit 3
    [[ -r $2 ]] || exit 4
    # In one go: what is told is what the stamp is of, also while somebody writes.
    part=$(mktemp) && trap 'rm -f -- "$part"' EXIT || exit 1
    head -c "$(($3 + 1))" -- "$2" >"$part" || exit 1
    (($(stat -c %s "$part") <= $3)) || exit 6
    stamp "$part" && echo && base64 -w0 "$part"
    ;;
  write)
    IFS= read -rd '' to < <(realpath -ez -- "$2" 2>/dev/null) && [[ -f $to ]] || exit 3
    dir=${to%/*}/
    [[ -w $to && -w $dir ]] || exit 4
    umask 077
    part=$(mktemp "$dir.lol.XXXXXX") && old=$(mktemp "$dir.lol.XXXXXX") || exit 1
    trap 'rm -f -- "$part" "$old"' EXIT
    head -c "$4" >"$part" || exit 1
    [[ $(stat -c %s "$part") == "$4" ]] || { echo 'It was cut off on its way.' >&2; exit 1; }
    new=$(stamp "$part")
    # Two of these at once: the second one sees what the first has written, in this folder or to this
    # file by another of its names.
    { exec 9<"$dir" 8<"$to" && flock -w 10 9 && flock -w 10 8; } || { echo 'Another save there takes too long.' >&2 && exit 1; }
    now=$(stamp "$to")
    # The answer to this very save was lost on its way.
    [[ $now == "$new" ]] && { printf '%s\n%s' "$new" "$to"; exit 0; }
    [[ $now == "$3" ]] || exit 11
    # In one step, as long as the new file can be all that the old one is: its owner, its group and
    # its rights, those beyond the usual ones too, and no other name leads to that one. Else into the
    # file itself, which keeps them.
    if [[ $(stat -c %h "$to") == 1 ]] && cp --attributes-only --preserve=mode,ownership,xattr -- "$to" "$part" 2>/dev/null; then
      mv -fT -- "$part" "$to" || exit 1
    else
      cat -- "$to" >"$old" || exit 1
      cat -- "$part" >"$to" || { cat -- "$old" >"$to"; exit 1; }
    fi
    printf '%s\n%s' "$new" "$to"
    ;;
esac
