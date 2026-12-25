# The whole lines of events.jsonl of session $1 that end before byte $2, at most $3 bytes of them
# or one line. Before them the byte they start at.
f=$web/$1/events.jsonl
[[ -r $f ]] || exit 3
size=$(stat -c %s "$f") to=$2 page=$3
((to <= size)) || to=$size
while :; do
  from=$((to > page ? to - page : 0))
  ((from == 0)) && break
  start=$((from + $(tail -c "+$from" "$f" | head -c "$((to - from + 1))" | head -n 1 | wc -c) - 1))
  # One line longer than a page: look at more.
  ((start < to)) && from=$start && break
  page=$((page * 4))
done
echo "$from"
tail -c "+$((from + 1))" "$f" | head -c "$((to - from))"
