# The public keys that may sign in here: ~/.ssh/authorized_keys.
#   trust <key>            lets it in; one that is there stays there once
#   distrust <key> <new>   takes its lines out, when <new> is in the file. An empty <new>: whoever it
#                          belongs to leaves, and nobody comes in its place
# Exit 7: the new key is not there. 9: the file keeps changing.
umask 077
f=~/.ssh/authorized_keys

# Prints the lines of stdin that hold the key $1 (type and base64), or with `-v` the others. Options
# may stand before a key, with spaces in quotes; a comment, or a key named inside an option, is none.
lines_of() { # key [-v]
  awk -v key="$1" -v others="${2:+1}" '
    function first(s,  i, c, quoted) {
      for (i = 1; i <= length(s); i++) {
        c = substr(s, i, 1)
        if (c == "\\" && quoted) i++
        else if (c == "\"") quoted = !quoted
        else if ((c == " " || c == "\t") && !quoted) return i - 1
      }
      return length(s)
    }
    {
      rest = $0
      sub(/\r$/, "", rest)
      sub(/^[ \t]+/, "", rest)
      if (rest !~ /^(ssh|ecdsa|sk)-/) { rest = substr(rest, first(rest) + 1); sub(/^[ \t]+/, "", rest) }
      split(rest, part, /[ \t]+/)
      is = $0 !~ /^[ \t]*#/ && part[1] " " part[2] == key
      if (is != (others == 1)) print
    }'
}

plain() { local type blob; read -r type blob _ <<<"$1"; echo "$type $blob"; }

# One at a time: a machine that is on the list under two names gets a new key from both at once. The
# setup brings flock where it is missing; until then a key may stand there twice.
alone() { exec 9<"${f%/*}" && { ! command -v flock >/dev/null || flock -w 10 9; }; }

case $1 in
trust)
  mkdir -p "${f%/*}" && alone || exit 1
  [[ -e $f ]] || : >"$f" || exit 1
  [[ -z $(lines_of "$(plain "$2")" <"$f") ]] || exit 0
  # Whoever asked may have hung up while this waited, and taken the key off by now. Then nobody reads
  # what is said here, and that ends it.
  echo || exit 1
  # The last line may have no end, and two keys in one line are none.
  [[ ! -s $f || -z $(tail -c 1 "$f") ]] || echo >>"$f"
  printf '%s\n' "$2" >>"$f"
  ;;
distrust)
  [[ -e $f ]] || { [[ -z $3 ]] && exit 0; exit 7; }
  alone || exit 1
  # The file behind a link is the one to write.
  f=$(readlink -f "$f") || exit 1
  old=$(plain "$2")
  was=$(mktemp "$f.XXXXXX") && new=$(mktemp "$f.XXXXXX") || exit 1
  trap 'rm -f -- "$was" "$new"' EXIT
  for i in 1 2 3; do
    cat "$f" >"$was" || exit 1
    [[ -z $3 || -n $(lines_of "$(plain "$3")" <"$was") ]] || exit 7
    [[ -n $(lines_of "$old" <"$was") ]] || exit 0
    # First a copy, for the mode and the owner, then what it is to hold.
    cp -p "$f" "$new" && lines_of "$old" -v <"$was" >"$new" || exit 1
    [[ $(stat -c '%u:%g %a' "$f") == "$(stat -c '%u:%g %a' "$new")" ]] ||
      { echo 'authorized_keys belongs to somebody else' >&2; exit 1; }
    # A full disk cuts a file short without a word: every other line has to be there.
    (($(grep -c '' "$new") + $(lines_of "$old" <"$was" | grep -c '') == $(grep -c '' "$was"))) || exit 1
    cmp -s "$f" "$was" && mv -f "$new" "$f" && exit 0
    sleep 0.1
  done
  exit 9
  ;;
esac
