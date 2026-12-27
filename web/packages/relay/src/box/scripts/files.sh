# The files of a folder, for the page: list <dir>, changed <dir>, read <path> <most>, or write
# <path> <stamp> <bytes> with the new text on stdin. Every answer begins with a line, or a NUL ends
# each part of it. 3: not there. 4: not allowed. 6: too large. 11: it is not what was read before.
stamp() { local sum; sum=$(sha256sum <"$1") && printf %s "${sum%% *}"; }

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
