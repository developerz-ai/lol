# Prints events.jsonl of session $1 from byte $2 on and then what is added. With $2 empty: from the
# first whole line of the last $3 bytes. Two lines come first: that byte, and the event before it that
# says how the todo list stood, or nothing. A new session of lol starts with an empty one.
umask 077
f=$web/$1/events.jsonl
[[ -d $web/$1 ]] || exit 3
[[ -e $f ]] || : >>"$f"
size=$(stat -c %s "$f")
from=$2
if [[ -z $from ]]; then
  from=$((size > $3 ? size - $3 : 0))
  # The byte before says whether a line starts here; else the next one is taken.
  ((from == 0)) || from=$((from + $(tail -c "+$from" "$f" | head -n 1 | wc -c) - 1))
fi
((from <= size)) || from=$size
# The end first, and more of it while there is none: a run of days has a file of many megabytes.
todo= back=1048576 low=$from
while [[ -z $todo ]] && ((low > 0)); do
  low=$((from > back ? from - back : 0)) back=$((back * 8))
  todo=$(tail -c "+$((low + 1))" "$f" | head -c "$((from - low))" | grep -aE '^\{.*"t":"(todo|session)".*\}$' | tail -n 1)
done
printf '%s\n%s\n' "$from" "$todo"
tail -c "+$((from + 1))" -f "$f" 2>/dev/null &
tail=$!
# It ends when the relay lets go, and also when the tail is killed: a page would else wait for ever.
{ leash; kill "$tail"; } <&0 >/dev/null 2>&1 &
wait "$tail"
kill $! 2>/dev/null
