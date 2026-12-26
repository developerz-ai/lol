# Watches a box for as long as the relay is connected, and prints JSON lines:
#   home      once: the home directory, the address of the tmux socket
#   vitals    each reading; oom: a program the kernel killed for memory
#   others    tmux sessions that are not lol's, when they changed
#   session   one of ours, when anything about it changed; gone: it is off the list
#   front     of a shell: the folder it is in and what runs there, when that changed
#   says      of a shell with a lol in it: that one's state, at each look
#   ready     after the first look at all sessions
# Its input is its remote control: `fast`, `slow`, `now` (look at the sessions), `all` (and at the
# rest), or an empty line (still there). When that ends, or nothing comes for five minutes, it ends too.
# $1: the awk program. $2: /proc, or what a test has in its place.
export LC_ALL=C
proc=${2:-/proc} disk=$HOME
[[ -d $HOME/workspace ]] && disk=$HOME/workspace
sock=${TMUX_TMPDIR:-/tmp}/tmux-$UID/default

# mawk would else wait for a full buffer of input.
awk=(awk)
awk -W version 2>&1 </dev/null | grep -qi '^mawk' && awk=(awk -W interactive)
exec > >(exec "${awk[@]}" -v page="$(getconf PAGESIZE 2>/dev/null || echo 4096)" "$1")

# What changes from one moment to the next is read with nothing but bash: no process is started for
# it. /proc/stat has a line per core and a very long one for the interrupts, so only its first.
brief() {
  local line
  read -r line <"$proc/stat" && printf '%s\n' "$line"
  while read -r line; do
    case $line in Mem[TA]* | Swap[TF]*) printf '%s\n' "$line" ;; esac
  done <"$proc/meminfo"
  read -r line <"$proc/loadavg" && printf '%s\n' "$line"
  read -r line <"$proc/uptime" && printf '%s\n' "$line"
  while read -r line; do printf '%s\n' "$line"; done <"$proc/net/dev"
}

# And the processes, the disk, the kernel's kills and other people's tmux: three processes and most
# of the cost, so only in every fifth reading.
vitals() { # full
  brief
  if [[ -n $1 ]]; then
    cat "$proc/vmstat" "$proc"/[0-9]*/stat 2>/dev/null
    # A network drive that is gone hangs; the numbers of the last look stay then.
    timeout 2 stat -f -c '@disk %S %b %f %a' "$disk"
  fi
  echo @end
  [[ -z $1 ]] || { others; says; }
}

# When it hangs, nothing is said about what is in it. Not into our own output: tmux hands that on to
# its server, and of one that stands still the awk behind it would never see the end.
others() {
  local line
  if [[ -S $sock ]]; then
    while IFS= read -r -t 3 line; do
      printf '%s\n' "$line"
      [[ $line != @others ]] || return
    done < <(
      timeout 2 tmux -u list-sessions \
        -F $'@x\t#{session_created} #{session_id}\t#{session_name}\t#{pane_current_command}\t#{pane_title}\t#{pane_current_path}' 2>/dev/null
      (($? == 124)) || echo @others
    )
  else
    echo @others
  fi
}

# A lol that somebody runs in a terminal has no link to us, but its title tells how it goes. One
# process, and only while there is one.
says() {
  local line
  [[ ${fronts[*]} == *' "lol"'* ]] || return 0
  while IFS= read -r -t 3 line; do
    printf '%s\n' "$line"
  done < <(
    timeout 2 tmux -u -L lol list-sessions -F $'@t\t#{session_name}\t#{pane_title}' 2>/dev/null </dev/null
  )
}

declare -A was=() fronts=() ran=()
# No process is started for a session that did not change: this runs every few seconds.
sessions() {
  local m d id meta state queued live code tries bye said last key kind here=' ' shells=()
  for m in "$web"/*/meta.json; do
    d=${m%/meta.json} id=${m%/meta.json}
    id=${id##*/}
    [[ -r $m && ! -e $d/closed ]] || continue
    here+="$id "
    meta= state= code=null tries=0 queued=false live=false bye=false
    [[ -r $d/state.json ]] && IFS= read -r -d '' state <"$d/state.json"
    [[ -e $d/queued ]] && queued=true
    alive "$id" && live=true && read -r kind <"$d/kind" && [[ $kind == shell ]] && shells+=("$id")
    [[ -r $d/code ]] && read -r code <"$d/code"
    tries_of "$id"
    key=$queued$live$code$tries$state
    [[ ${was[$id]-} == "$key" ]] && continue
    was[$id]=$key
    said=null last=
    if [[ $live$queued == falsefalse ]]; then
      tail -n 1 "$d/events.jsonl" 2>/dev/null | grep -q '"t":"bye"' && bye=true
      if [[ -z $state ]]; then
        # It never got to work: what lol said about it, or what stood on the screen.
        said=$(tail -c 16384 "$d/events.jsonl" 2>/dev/null | grep -a '^{.*"t":"notice".*}$' | tail -n 1)
        [[ -r $d/last ]] && IFS= read -r -d '' last <"$d/last"
        to_json "$last" && last=$json
      fi
    fi
    IFS= read -r -d '' meta <"$m"
    state=${state//$'\n'/ }
    printf '{"t":"session","id":"%s","queued":%s,"live":%s,"code":%s,"tries":%s,"bye":%s,"meta":%s,"state":%s,"said":%s,"last":"%s"}\n' \
      "$id" "$queued" "$live" "${code:-null}" "${tries:-0}" "$bye" "${meta//$'\n'/ }" "${state:-null}" "${said:-null}" "$last"
  done
  for id in "${!was[@]}"; do
    [[ $here == *" $id "* ]] && continue
    unset "was[$id]" "fronts[$id]" "ran[$id]"
    printf '{"t":"gone","id":"%s"}\n' "$id"
  done
  ((${#shells[@]} == 0)) || tell_fronts "${shells[@]}"
}

# One process for all shells together, and none while they do nothing: a folder can only be read off
# a link, and going there instead would hang with a network drive that is gone.
tell_fronts() {
  local id at front runs json now links=()
  local -A who=() names=() words=()
  for id in "$@"; do
    front_of "$id" || continue
    # How long it has run, in nanoseconds: the same number is the same folder.
    now= && read -r now 2>/dev/null <"/proc/$front/schedstat"
    [[ $now && ${ran[$id]-} == "$front $now" ]] && continue
    ran[$id]="$front $now"
    who[$front]=$id names[$id]=null words[$id]=$runs links+=("$front/cwd")
    [[ -z $runs ]] || { to_json "$runs" && names[$id]="\"$json\""; }
  done
  ((${#links[@]})) || return 0
  while IFS= read -r -d '' at; do
    id=${who[${at%%/*}]-}
    to_json "${at#* }"
    [[ -z $id || ${fronts[$id]-} == "$json ${names[$id]}" ]] && continue
    fronts[$id]="$json ${names[$id]}"
    # For a restart of the server: `again` in session.sh.
    printf %s "${at#* }" >"$web/$id/at" && printf %s "${words[$id]}" >"$web/$id/ran"
    printf '{"t":"front","id":"%s","dir":"%s","runs":%s}\n' "$id" "$json" "${names[$id]}"
  done < <(cd /proc && find "${links[@]}" -maxdepth 0 -printf '%p %l\0' 2>/dev/null)
}

to_json "$HOME"
printf '{"t":"home","home":"%s"}\n' "$json"
sessions
echo '{"t":"ready"}'
vitals full

# Vitals every `every` beats; sessions at each, as they cost next to nothing. The second reading
# comes soon: only two of them tell a speed.
beat=0.5 every=1 n=99 since=99 quiet=0 mode=slow
while :; do
  if IFS= read -r -t "$beat" word; then
    quiet=0
    case $word in
    fast | slow) mode=$word ;;
    now) n=$((n - 1)) ;;
    all) n=99 since=99 ;;
    *) continue ;;
    esac
  elif (($? <= 128)); then
    exit 0
  else
    quiet=$((quiet + ${beat%.*}))
    ((quiet > 300)) && exit 0
  fi
  if [[ $mode == fast ]]; then beat=2 every=1 full=5; else beat=5 every=6 full=1; fi
  sessions
  n=$((n + 1))
  if ((n >= every)); then
    n=0 since=$((since + 1))
    if ((since >= full)); then since=0; vitals full; else vitals ''; fi
  fi
done
