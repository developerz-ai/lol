# Starts, queues, resumes and ends sessions. $1 says which; the rest is told at each.
# Two relays may look after one server: the lock makes each step one step.
# $run_text and $conf_text, set before this, are the files `run` and `tmux.conf` there.
umask 077
mkdir -p "$web" && exec 9>"$web/.lock" && flock -w 60 9 || exit 75

put() { printf '%s\n' "$2" >"$1.new" && mv -f "$1.new" "$1"; }

# Whoever holds the lock waits for nobody without an end: a tmux that stands still (stopped, or its
# server out of memory) would hold up every start and every close. Ours has longer than the user's:
# a slow answer of theirs costs a folder, one of ours a start. And what tmux says is taken by
# `read -t`, never by `$(…)`: tmux hands its output on to its server, so of one that stands still that
# has no end, also when the client was killed.
t() { timeout 5 tmux -u -L lol "$@"; }
SILENT='tmux on the server does not answer.'

# Asks the user's own tmux: `said` is its last line, `code` how that went, empty when it never told,
# and `one` the number of the session that $was names, as `<when it began> <name>`: in the probe's
# milliseconds, the second and then its number, as two of one second would be the same otherwise.
theirs() {
  local line
  said='' code=''
  while IFS= read -r -t 6 line; do
    if [[ $line =~ ^\$([0-9]+)\ ([0-9]+)\ (.*)$ ]]; then
      line="$((BASH_REMATCH[2] * 1000 + BASH_REMATCH[1] % 1000)) ${BASH_REMATCH[3]}"
      [[ $line != "$was" ]] || one="\$${BASH_REMATCH[1]}"
    elif [[ $line == =* ]]; then
      code=${line#=}
    else
      said=$line
    fi
  done < <(
    timeout 5 tmux -u "$@" 2>&1 </dev/null 9>&-
    echo "=$?"
  )
}

# The lol of before is gone from session $1. Its window can end a moment before it does, and a second
# lol in one directory does not start.
settle() {
  local d=$web/$1 pid i
  pid=$(grep -o '"pid":[0-9]*' "$d/state.json" 2>/dev/null | head -n 1)
  pid=${pid#*:}
  [[ $pid ]] || return 0
  for ((i = 0; i < 100; i++)); do
    # Its number may be somebody else's by now: only its environment says who it is.
    tr '\0' '\n' 2>/dev/null <"/proc/$pid/environ" | grep -qxF "LOL_LINK=$d" || return 0
    ((i != 60)) || kill -9 "$pid" 2>/dev/null
    sleep 0.1
  done
}

# Fails, with the session still in the queue, when the disk takes nothing: one that runs and has no
# number here would be taken for dead, and begun a second time beside itself.
launch() {
  local id=$1 d=$web/$1 server=() pid i runs
  settle "$id"
  t list-sessions &>/dev/null
  runs=$?
  ((runs != 124)) || { echo "$SILENT" >&2; return 1; }
  [[ -e $d/state.json ]] && mv -f "$d/state.json" "$d/was.json"
  rm -f "$d/in" "$d/code" "$d/last" "$d/pid"
  [[ $(cat "$web/run" 2>/dev/null) == "$run_text" ]] || put "$web/run" "$run_text"
  [[ $(cat "$web/tmux.conf" 2>/dev/null) == "$conf_text" ]] || put "$web/tmux.conf" "$conf_text"
  if ((runs != 0)); then
    # The tmux server in a scope of its own: one started plainly can end with this sign-in.
    export XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-/run/user/$UID}
    server=(systemd-run --user --scope --quiet --collect)
    "${server[@]}" true &>/dev/null </dev/null || server=()
  fi
  # 9>&-: the tmux server would keep the lock for as long as it runs.
  read -r -t 21 pid < <(timeout 20 "${server[@]}" tmux -u -L lol -f "$web/tmux.conf" new-session -d \
    -P -F '#{pane_pid}' -s "$id" -x 120 -y 40 bash "$web/run" "$id" 2>&1 </dev/null 9>&-)
  if [[ $pid =~ ^[0-9]+$ ]]; then
    put "$d/pid" "$pid" || { t kill-session -t "=$id" &>/dev/null; return 1; }
    # Until it is what it will be: on a slow server that takes seconds, and one that is neither
    # queued nor alive in between would be taken for dead and started twice.
    for ((i = 0; i < 600; i++)); do
      alive "$id" || [[ -e $d/code || ! -e /proc/$pid ]] && break
      sleep 0.05
    done
    ((${#server[@]} == 0)) || protect
  else
    # Without a word it may have begun all the same. With one, such as a name that is taken, what is
    # there under it is not ours to end.
    [[ $pid ]] || t kill-session -t "=$id" &>/dev/null
    put "$d/last" "${pid:-$SILENT}"
    put "$d/code" 125
  fi
  rm -f "$d/queued"
}

# Where we may, the OOM killer is told to spare the tmux server: with it every session would go.
protect() {
  local pid
  read -r -t 5 pid < <(t display-message -p '#{pid}') && ((pid > 1)) &&
    if ((UID == 0)); then echo -600 >"/proc/$pid/oom_score_adj"; else
      sudo -n sh -c 'echo -600 >"/proc/$1/oom_score_adj"' _ "$pid"
    fi
} &>/dev/null

# Starts what waits, oldest first, while fewer than $1 lols work. One that waits for a person, or is
# done, takes no place.
fill() {
  local limit=$1 busy=0 d id state
  for d in "$web"/*/; do
    d=${d%/} id=${d##*/}
    [[ -e $d/closed || -e $d/queued || $(cat "$d/kind" 2>/dev/null) != lol ]] && continue
    alive "$id" || continue
    state=$(cat "$d/state.json" 2>/dev/null)
    [[ -z $state || $state == *'"state":"working"'* ]] && busy=$((busy + 1))
  done
  for d in "$web"/*/queued; do
    ((busy < limit)) && [[ -e $d ]] || break
    d=${d%/queued}
    launch "${d##*/}" || return
    busy=$((busy + 1))
  done
}

need_tmux() { command -v tmux >/dev/null || exit 5; }

case $1 in
new) # id kind dir model meta line limit like: prints how it went, and the folder it is in
  need_tmux
  d=$web/$2 dir=$4 now=
  # Where session $9 is now: one of ours, or after `x-` one of the user's own tmux. When nobody can
  # tell, the folder that was given; and home when that is gone too, as nobody chose it.
  if [[ $9 == x-* ]]; then
    IFS= read -r -d '' -t 2 now < <(timeout 2 tmux -u display-message -p -t "=${9#x-}:" '#{pane_current_path}')
  elif [[ $9 ]]; then
    front_of "$9" && now=$(readlink "/proc/$front/cwd")
  fi
  now=${now%$'\n'}
  [[ $now && -d $now ]] && dir=$now
  [[ -d $dir || -z $9 ]] || dir=$HOME
  [[ -d $dir ]] || exit 4
  to_json "$dir"
  mkdir "$d" || exit 1 # one that is there already is not ours to tidy away
  # The meta last: from there on the probe sees it, and it must not look like one that has ended.
  : >"$d/queued" && put "$d/kind" "$3" && put "$d/dir" "$dir" &&
    { [[ -z $5 ]] || put "$d/model" "$5"; } && { [[ -z $7 ]] || put "$d/line" "$7"; } &&
    put "$d/meta.json" "{\"dir\":\"$json\",${6#\{}" &&
    { [[ $3 != shell ]] || launch "$2"; } || { rm -rf -- "${d:?}"; exit 1; }
  [[ $3 == shell ]] || fill "$8"
  if [[ -e $d/queued ]]; then echo queued; else echo; fi
  printf %s "$dir"
  [[ ! -e $d/last ]] || cat "$d/last" >&2
  ;;
fill) # limit
  need_tmux
  fill "$2"
  ;;
again) # seconds: the shells that a restart of the server has ended, each where it was; one at least,
  # and `more` when the time is up before the last
  command -v tmux >/dev/null || exit 0
  began=0
  while read -r word booted; do [[ $word != btime ]] || break; done </proc/stat
  for d in "$web"/*/; do
    d=${d%/} id=${d##*/}
    [[ -s $d/pid && ! -e $d/closed && ! -e $d/code && $(<"$d/kind") == shell ]] || continue
    # One that was killed since then was ended by somebody, or by the kernel.
    alive "$id" || (($(stat -c %Y "$d/pid") >= booted)) && continue
    at= ran=
    [[ -r $d/at ]] && IFS= read -r -d '' at <"$d/at"
    [[ -r $d/ran ]] && IFS= read -r -d '' ran <"$d/ran"
    ((SECONDS < $2 || !began)) || { echo more; break; }
    began=1
    # Where it was last, or began when it never went anywhere; home when that is gone.
    at=${at:-$(<"$d/dir")}
    [[ -d $at ]] || at=$HOME
    put "$d/dir" "$at"
    put "$d/hello" "The server was restarted. This is a new terminal${ran:+; ${ran//[[:cntrl:]]/} ran in the last}."
    launch "$id" || exit 1
  done
  ;;
resume) # id lol-session by-itself limit
  need_tmux
  d=$web/$2
  [[ -d $d && ! -e $d/closed ]] || exit 3
  [[ -d $(<"$d/dir") ]] || exit 4
  if [[ $4 == yes ]]; then
    if ! alive "$2" && [[ ! -e $d/queued ]]; then
      tries_of "$2"
      ((tries < 3)) || exit 6
      # The queue first: nobody is to see it neither queued nor alive. And counted, or not at all.
      : >"$d/queued" && put "$d/tries" "$((tries + 1)) $(date +%s)" &&
        { [[ -z $3 ]] || put "$d/resume" "$3"; } || { rm -f "$d/queued"; exit 1; }
    fi
  else
    rm -f "$d/tries"
    if [[ -e $d/queued ]]; then
      # Somebody does not want to wait: now, over the limit. It counts as working from here on, and
      # the lock lets it leave the queue only once.
      launch "$2" || exit 1
    elif ! alive "$2"; then
      { [[ -z $3 ]] || put "$d/resume" "$3"; } && : >"$d/queued" || exit 1
    fi
  fi
  fill "$5"
  [[ ! -e $d/queued ]] || echo queued
  [[ ! -e $d/last ]] || cat "$d/last" >&2
  ;;
end-other) # name began: the session of the user's own tmux that has this name since then
  one='' was="$3 $2"
  theirs list-sessions -F '#{session_id} #{session_created} #{session_name}'
  # By its number, as the name may be another one's a moment later. A tmux that was started again since
  # gives the numbers anew, so it looks at the second once more, in one step with the end.
  [[ $code != 0 || ! $one ]] ||
    theirs if-shell -F -t "$one" "#{==:#{session_created},${3%???}}" "kill-session -t '$one'"
  case $code:$said in
    0:*) ;;
    # Gone already is what was wanted.
    1:'no server running'* | 1:*'(No such file or directory)' | 1:"can't find session"*) ;;
    124:* | :*) echo "$SILENT" >&2; exit 1 ;;
    *) echo "${said:-tmux on the server failed.}" >&2; exit 1 ;;
  esac
  ;;
end) # id limit by-itself
  d=$web/$2
  [[ -d $d ]] || exit 3
  # The server is on its way down and has ended it: `again` begins it after that.
  [[ $4 != yes || $(systemctl is-system-running 2>/dev/null) != stopping ]] || exit 1
  : >"$d/closed"
  rm -f "$d/queued"
  flock -u 9
  if alive "$2"; then
    if [[ -p $d/in ]]; then
      into "$d" '{"t":"line","text":"/exit"}' 2
      for ((i = 0; i < 50; i++)); do alive "$2" || break; sleep 0.1; done
    fi
    t kill-session -t "=$2" &>/dev/null
  fi
  # What it left in the background goes with it.
  XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-/run/user/$UID} \
    timeout 10 systemctl --user stop "lol-$2-*.scope" &>/dev/null
  flock -w 30 9 && [[ -z $3 ]] || fill "$3"
  # A week later nobody looks at it any more.
  for old in $(find "$web" -mindepth 2 -maxdepth 2 -name closed -mtime +7 -printf '%h\n'); do
    [[ ${old##*/} =~ ^[a-z0-9]+$ ]] && rm -rf -- "${web:?}/${old##*/}"
  done
  ;;
esac
exit 0
