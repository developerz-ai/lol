# Put before every script that deals with sessions. A session is a directory, $web/<id>:
#   meta.json   what the relay wrote when it was made; never changed
#   kind dir model   the same, for bash; line: the first line, until lol has it
#   queued      waits for a free place    closed   taken off the list, deleted after a week
#   pid code last    of the process in its window: number, exit code, last words when it failed
#   at ran      of a shell: the folder it was in last and the program in front
#   resume tries     lol's own session to go on with; how often it did by itself, and when last
#   events.jsonl state.json in   lol's link (docs/idea/15-contracts.md § 14)
web=$HOME/.lol/web

# The process in the window of session $1 runs. Read from /proc, so it costs no process.
alive() {
  local pid= a= b= c=
  [[ -r $web/$1/pid ]] && read -r pid <"$web/$1/pid"
  [[ $pid && -r /proc/$pid/cmdline ]] || return 1
  { IFS= read -r -d '' a; IFS= read -r -d '' b; IFS= read -r -d '' c; } 2>/dev/null <"/proc/$pid/cmdline"
  [[ $b == "$web/run" && $c == "$1" ]]
}

# The process that has the terminal of the window of session $1, in `front`, with its name in `runs`:
# that is empty when it is the shell itself, at its prompt. Costs no process.
front_of() {
  local pid= line=
  local -a stat
  front= runs=
  { read -r pid <"$web/$1/pid" && read -r line <"/proc/$pid/stat"; } 2>/dev/null || return
  # `pid (name) state parent group session tty front …`: only the name can hold a `)`.
  stat=(${line##*) })
  { read -r line <"/proc/${stat[5]}/stat"; } 2>/dev/null || return
  front=${stat[5]} stat=(${line##*) })
  [[ ${stat[1]} == "$pid" ]] && return
  runs=${line#*(} runs=${runs%)*}
}

# How often session $1 went on by itself of late, in `tries`: a day after the last time it is none.
# What goes round in circles does so within the hour.
tries_of() {
  local at= now
  tries=0
  [[ -r $web/$1/tries ]] && read -r tries at <"$web/$1/tries"
  printf -v now '%(%s)T' -1
  ((now - ${at:-0} < 86400)) || tries=0
}

# $1 as the inside of a JSON string, in `json`: all of it, as a folder may be named with any sign.
to_json() {
  local i sign code
  json=${1//\\/\\\\} json=${json//\"/\\\"}
  [[ $json == *[[:cntrl:]]* ]] || return 0
  for ((i = 1; i < 32; i++)); do
    printf -v code '\\x%02x' "$i"
    printf -v sign "$code"
    printf -v code '\\u%04x' "$i"
    json=${json//"$sign"/"$code"}
  done
}

# For a script that stays: ends when its input does, or when the relay was not heard for five
# minutes, as a connection can die without either side being told.
leash() {
  while IFS= read -r -t 300 _; do :; done
}
