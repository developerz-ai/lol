# One line of input, $2 bytes from stdin, into the `in` of session $1, within $3 seconds. Exit codes
# of `into`, and 8: the line did not get here whole; 9: lol is not up yet.
umask 077
d=$web/$1
alive "$1" || exit 3
# A connection that is lost looks like the end of the line.
line=$(cat)
[[ $(LC_ALL=C; echo ${#line}) == "$2" ]] || exit 8
# While its window lives and nobody reads, lol is on its way: on a slow server that takes seconds.
for ((i = 0; i < 400; i++)); do
  [[ -p $d/in ]] && read_there "$d/in" && break
  alive "$1" || exit 3
  ((i < 399)) || exit 9
  sleep 0.05
done
# The first line, from the start of the session, is on its way there too: it goes before this one.
for ((i = 0; i < 400; i++)); do [[ -e $d/line ]] || break; sleep 0.05; done
into "$d" "$line" "$3"
exit
