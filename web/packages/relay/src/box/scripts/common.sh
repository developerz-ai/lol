# Put before every script that deals with sessions. A session is a directory, $web/<id>:
#   meta.json   what the relay wrote when it was made; never changed
#   kind dir model   the same, for bash; line: the first line, until lol has it
#   queued      waits for a free place    closed   taken off the list, deleted after a week
#   pid code last    of the process in its window: number, exit code, last words when it failed
#   resume tries     lol's own session to go on with, and how often it did by itself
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

# For a script that stays: ends when its input does, or when the relay was not heard for five
# minutes, as a connection can die without either side being told.
leash() {
  while IFS= read -r -t 300 _; do :; done
}
