# Installs lol, or brings it up to date. $1: the installer. $2: the oldest version with the link.
version() { "$1" --version 2>/dev/null | awk '{ print $2; exit }'; }
# A build by hand says -dev: whoever puts one there knows what is in it.
new_enough() { [[ $1 == *-dev* || $(printf '%s\n' "$2" "$1" | sort -V | head -n 1) == "$2" ]]; }
old() { fail "lol $1 is too old for this page, which needs $2. It tries again by itself$3"; }
log=$(mktemp)
trap 'rm -f "$log"' EXIT
lol=$(command -v lol) || lol=$HOME/.local/bin/lol
if [[ -x $lol ]]; then
  before=$(version "$lol")
  # Never in the place of somebody's own work.
  [[ $before != *-dev* ]] || { echo "lol $before"; exit 0; }
  if timeout 300 "$lol" update &>"$log"; then
    after=$(version "$lol")
    new_enough "$after" "$2" || old "$after" "$2"
    if [[ $after == "$before" ]]; then echo "lol $after"; else echo "lol $before → $after"; fi
    exit 0
  fi
  new_enough "$before" "$2" || old "$before" "$2" "; the update failed: $(reason "$log")"
  echo "lol $before; the update failed: $(reason "$log")"
  exit 0
fi
if have curl; then get=(curl -fsSL --retry 3); elif have wget; then get=(wget -qO-); else
  fail 'It needs curl to install lol'
fi
# Into a file first: a download that is cut off runs nothing.
script=$(mktemp)
trap 'rm -f "$log" "$script"' EXIT
"${get[@]}" "$1" >"$script" 2>"$log" || fail "The installer could not be loaded: $(reason "$log")"
timeout 600 sh "$script" &>"$log" || fail "$(grep '^lol install:' "$log" | tail -n 1 | sed 's/^lol install: //')"
after=$(version "$HOME/.local/bin/lol")
[[ -n $after ]] || fail 'lol was installed, but it does not run here'
new_enough "$after" "$2" || old "$after" "$2"
echo "lol $after"
