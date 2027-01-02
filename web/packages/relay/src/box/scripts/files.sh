# The files of a folder, for the page: list <dir>,
# read <path> <most> [<line or end> <largest> [<line> <from> <to> <stamp> of a part the page has]], or
# write <path> <stamp> <bytes> with the new text on stdin. Every answer begins with a line, or a NUL
# ends each part of it.
# 3: not there. 4: not allowed. 6: too large. 11: it is not what was read before.
# 18: too large for a part of it, too.
export LC_ALL=C # the relay reads what went wrong
rights() { stat -c %u-%g-%a -- "$1"; }
stamp() { local sum; sum=$(sha256sum <"$1") && printf %s "${sum%% *}"; }
# The bytes of file 3 from one place up to another: `tail` goes there without reading what is before.
span() { tail -c "+$(($1 + 1))" /dev/fd/3 | head -c "$(($2 - $1))"; }
# Whoever reads the same input next begins so many bytes further on.
ahead() { dd skip="$1" iflag=skip_bytes count=0 status=none; }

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
  read)
    [[ -f $2 ]] || exit 3
    [[ -r $2 ]] || exit 4
    # In one go: what is told is what the stamp is of, also while somebody writes.
    part=$(mktemp) && trap 'rm -f -- "$part"' EXIT || exit 1
    head -c "$(($3 + 1))" -- "$2" >"$part" || exit 1
    place=
    if (($(stat -c %s "$part") > $3)); then
      [[ ${4-} ]] || exit 6
      # Opened once: it may become another file meanwhile. One that grows is as it was when it began.
      { exec 3<"$2"; } && size=$(stat -Lc %s /dev/fd/3) || exit 1
      ((size <= $5)) || exit 18
      # There are `above` lines before the byte `at`. From a part that the page has they are counted
      # on, while the file has the same there: else a log of gigabytes is read whole each time
      # something was written at its end.
      at=0 above=0
      if [[ ${9-} ]] && (($7 < $8 && $8 - $7 <= $3)) && [[ $(span "$7" "$8" | sha256sum) == "$9 "* ]]; then
        at=$7 above=$(($6 - 1))
      fi
      # It is read from a place in it, for a pipe takes longer than the counting: `/dev/fd/3` is at its
      # start each time, and 3 itself where the last one stopped.
      from=$size
      if [[ $4 != end ]]; then
        (($4 > above)) || at=0 above=0
        from=$((at + $({ ahead "$at" && head -n "$(($4 - 1 - above))"; } </dev/fd/3 | wc -c)))
      fi
      if ((from < size)); then
        at=$from above=$(($4 - 1))
      else
        # To its end, which may be further on by now.
        ahead "$at" <&3 && above=$((above + $(wc -l <&3))) && read -r _ at </proc/self/fdinfo/3 || exit 1
      fi
      # As much before that line as after it, as far as there is some.
      from=$((from - $3 / 2)) last=$((size - $3))
      from=$((from > last ? last : from)) from=$((from < 0 ? 0 : from))
      above=$((above - $(span "$from" "$at" | wc -l)))
      place="$from $above $size"
      span "$from" "$((from + $3))" >"$part" || exit 1
    fi
    { if [[ $place ]]; then printf %s "$place"; else stamp "$part"; fi; } && echo && base64 -w0 "$part"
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
    # file itself, which keeps them. Who may not give a file away hears nothing of it from `cp`.
    if [[ $(stat -c %h "$to") == 1 ]] && cp --attributes-only --preserve=mode,ownership,xattr -- "$to" "$part" 2>/dev/null &&
      [[ $(rights "$part") == "$(rights "$to")" ]]; then
      mv -fT -- "$part" "$to" || exit 1
    else
      cat -- "$to" >"$old" || exit 1
      cat -- "$part" >"$to" || { cat -- "$old" >"$to"; exit 1; }
    fi
    printf '%s\n%s' "$new" "$to"
    ;;
esac
