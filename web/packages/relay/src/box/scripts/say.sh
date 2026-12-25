# One line of input, $2 bytes from stdin, into the `in` of session $1, within $3 seconds. Exit codes
# of `into`, and 8: the line did not get here whole.
umask 077
d=$web/$1
alive "$1" && [[ -p $d/in ]] || exit 3
# A connection that is lost looks like the end of the line.
line=$(cat)
[[ $(LC_ALL=C; echo ${#line}) == "$2" ]] || exit 8
# lol has made its FIFO a moment before it reads.
for i in 1 2 3 4 5; do
  read_there "$d/in" && break
  ((i < 5)) || exit 3
  sleep 0.05
done
# The first line, from the start of the session, is on its way there too: it goes before this one.
for ((i = 0; i < 400; i++)); do [[ -e $d/line ]] || break; sleep 0.05; done
into "$d" "$line" "$3"
exit
