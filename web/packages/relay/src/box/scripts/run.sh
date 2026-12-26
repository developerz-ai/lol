#!/usr/bin/env bash
# One session in its tmux window: `bash run <id>`. For lol it runs itself once more inside the
# user's login shell (`bash run <id> inside`), so that PATH and the keys of their profile are there.
# The relay writes this file at every start of a session.
id=$1 d=$HOME/.lol/web/$1

inside() {
  cd -- "$(<"$d/dir")" || exit 1
  unset LOL_WEB_RUN LOL_WEB_SESSION
  local lol args=()
  lol=$(command -v lol) || lol=$HOME/.local/bin/lol
  [[ -x $lol ]] || { echo 'lol is not installed on this server.'; exit 127; }
  if [[ -s $d/resume ]]; then
    args=("--resume=id:$(<"$d/resume")")
  elif [[ -s $d/model ]]; then
    args=(-m "$(<"$d/model")")
  fi
  # The first line goes the way every later one goes. Twice in the background: so it is no child of
  # lol, which would not know it.
  [[ -s $d/line ]] && ( first_line & ) </dev/null &>/dev/null
  LOL_LINK=$d exec "$lol" "${args[@]}"
}

first_line() {
  local i
  for ((i = 0; i < 1200; i++)); do
    [[ -p $d/in ]] && into "$d" "$(<"$d/line")" 60 && rm -f "$d/line" && return
    sleep 0.05
  done
}

# A cgroup of its own with less than the machine has, where there is a systemd for the user: a test
# that eats all memory then dies alone. OOMPolicy is not known before systemd 253.
scope=()
own_scope() {
  local ram swap keep max unit=lol-$id-$$ try policy
  export XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-/run/user/$UID}
  [[ -S $XDG_RUNTIME_DIR/bus || -S $XDG_RUNTIME_DIR/systemd/private ]] || return
  command -v systemd-run >/dev/null || return
  ram=$(awk '/^MemTotal:/ { print $2 }' /proc/meminfo)
  swap=$(awk '/^SwapTotal:/ { print $2 }' /proc/meminfo)
  keep=$((ram * 15 / 100))
  ((keep < 524288)) && keep=524288
  ((keep > ram / 4)) && keep=$((ram / 4))
  max=$((ram - keep))
  for policy in continue ''; do
    try=(systemd-run --user --scope --quiet --collect
      -p "MemoryMax=${max}K" -p "MemoryHigh=$((max * 9 / 10))K" -p "MemorySwapMax=$((swap / 2))K"
      -p CPUWeight=50 -p IOWeight=50 ${policy:+-p "OOMPolicy=$policy"})
    "${try[@]}" --unit="$unit-try" true &>/dev/null && scope=("${try[@]}" --unit="$unit") && return
  done
}

if [[ ${2:-} == inside ]]; then
  inside
fi

cd -- "$(<"$d/dir")" || exit 1
trap : INT QUIT
# Before sshd, tmux and the user's own services when memory runs out, and behind them for the CPU.
{ echo 300 >/proc/self/oom_score_adj; } 2>/dev/null
renice -n 5 -p $$ &>/dev/null
ionice -c 2 -n 7 -p $$ &>/dev/null
[[ ${LC_ALL:-}${LC_CTYPE:-}${LANG:-} == *[Uu][Tt][Ff]* ]] || export LANG=C.UTF-8
export COLORTERM=truecolor SHELL=${SHELL:-/bin/bash}
own_scope

# bash would write "Killed", with its command line, on the screen of one that was.
exec 5>&2 2>/dev/null
if [[ $(<"$d/kind") == shell ]]; then
  [[ ! -s $d/hello ]] || { printf '\e[2m%s\e[0m\n' "$(<"$d/hello")" && rm -f "$d/hello"; }
  "${scope[@]}" "$SHELL" -l 2>&5 5>&-
else
  shell=$SHELL
  [[ ${shell##*/} =~ ^(bash|zsh|fish|ksh|dash|sh)$ ]] || shell=/bin/bash
  LOL_WEB_RUN=$0 LOL_WEB_SESSION=$id "${scope[@]}" \
    "$shell" -lic 'exec bash "$LOL_WEB_RUN" "$LOL_WEB_SESSION" inside' 2>&5 5>&-
fi
code=$?
# Why it did not work, for the page. A shell that was used ends with the code of its last command,
# which is nobody's failure.
if ((code != 0)) && { [[ $(<"$d/kind") == lol ]] || ((SECONDS < 3)); }; then
  tmux capture-pane -p -t "$TMUX_PANE" 2>/dev/null | grep -v '^[[:space:]]*$' | tail -n 6 >"$d/last"
fi
echo "$code" >"$d/code"
